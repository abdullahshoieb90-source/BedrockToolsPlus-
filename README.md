# BedrockToolsPlus

## Upstream synchronization

Compatibility signatures, SDK offsets, and interaction-hook ABI are updated from [QYCottage/BedrockTools](https://github.com/QYCottage/BedrockTools) at `3de9a7d641c8222a9bf536d828449a27b58cd20a` (v1.5.8, Minecraft Bedrock `1.26.60.X`). The shader-color and selection-material offsets also incorporate the upstream 1.26.60 rendering fix from `c5bf5347fc8d`. Upstream modules and their overlay bridge are not included; Plus modules can be extended independently. Plus branding, resources, configuration migration, and build optimizations are retained. The upstream MIT notice is preserved in `LICENSE.upstream`; the Plus license remains in `LICENSE`.

Android builds are provided by the build workflow; host tests do not validate offsets or hooks against a running game.

## Introduction

BedrockToolsPlus is an open-source native mod for Minecraft Bedrock on Android, made for [LeviLauncher](https://github.com/LiteLDev/LeviLaunchroid). It adds a collection of visual, HUD, and utility modules while also providing a small C++ SDK and event system for native mod development.

The source is public so people can study how a real LeviLauncher mod is structured, learn from it, and use the SDK as a starting point for their own mods.

## Features

- Native C++20 mod built for LeviLauncher and Preloader
- 14 configurable modules in the main pack, plus single-module packs built from the same tree
- Public headers for Minecraft wrappers, offsets, signatures, and utilities
- Typed event system with runtime subscriptions for other native mods
- LeviLauncher mod-menu integration and persistent configuration
- Open-source and designed to be practical to extend

## Modules

**Visual:** Hitbox, Block Outline, Wings, Jump Circle, Damage Circle, Hit Range

**HUD:** Effect Display, Crosshair, Inventory HUD, Armor

**Misc:** Hit Sound, CommentKey, Command Hotkey, Click Limiter

**Performance:** Sodium

### Standalone packs

Some modules are not part of `BedrockToolsPlus.levipack` at all: they are built from the same source tree into their own single-module package, so they can be installed on their own without the rest. Each one is a separate target in `xmake.lua` and a separate artifact of the build workflow.

| Pack | Module |
|---|---|
| `ChestStealer.levipack` | Chest Stealer |
| `AutoBow.levipack` | Auto Bow |
| `AutoArmor.levipack` | Auto Armor |
| `BetterF3.levipack` | Better F3 |
| `TrajectoryPreview.levipack` | Trajectory Preview |
| `ItemHighlighter.levipack` | Item Highlighter |
| `ImmersivePortals.levipack` | Immersive Portals |

A standalone pack carries only the hooks its own module needs, keeps its settings in its own `config.json` (for example `/sdcard/games/ChestStealer/config.json`), and shows up as its own entry in the launcher's mod list — it does not add anything to the BedrockToolsPlus menu.

`Sodium.levipack` is built the same way, with one difference: Sodium is also a module of `BedrockToolsPlus.levipack`, so that pack is the same module for players who only want this one.

### On-screen buttons

**Auto Armor**, **Chest Stealer** and **Auto Bow** each draw a floating keycap, the way Better F3 does, because none of them has an overlay of its own: without a button the only way to switch one off mid-game is to leave the world and open the mod menu. Tapping it toggles the module; the keycap is grey while the module is off and green while it is on, so the state can be read at a glance. Each one carries its own glyph (a chestplate, a chest, a bow) so three installed packs are told apart, and each can be moved in the HUD Editor or hidden with its **Show Screen Button** setting (on by default).

The keycap always shows the module's real state, including a toggle made from the mod menu or a keybind. It has to work that way round: the launcher owns the on/off state of a `Toggle`-behaviour button and offers no way to push a state into it, and it also fires a "switched off" event whenever such a button's overlay is merely hidden — which would turn the module off behind the player's back. These buttons are therefore plain `Click` buttons whose artwork the module re-registers whenever its state changes.

## Hitbox

**Hitbox** draws the collision boxes of nearby entities and players, plus optional eye and look lines, as a world-space overlay.

- Boxes are drawn at the interpolated render position the game draws each entity at, not at the raw collision AABB. The raw box snaps a whole tick of movement ahead of the smoothly moving body, which reads as the hitbox lagging behind the player; **Smooth Boxes** (on by default) derives the interpolation phase from each entity's own box samples, so a stalled tick callback (for example while gliding with a firework-boosted elytra) can never leave a box frozen behind the player. Turning it off gives the plain tick boxes back.
- **Show Entities**, **Show Players** and **Show Items** pick which groups are drawn, **Hitbox Color** and **Show Items Color** style them, and **Line Thickness** above 1 draws real camera-facing geometry because most mobile GLES drivers ignore native line width. Box and line colors remain independent of the game's shader tint in both camera perspectives.
- There is no Range setting any more: the module scans a fixed ~128-block radius around you (far beyond the ~50-block sight the overlay is used at) and draws everything the game fetches there. **Show Entities**, **Show Players** and **Show Items** decide which groups are drawn — turn **Show Items** off if a mob/item farm floods the screen.
- **Show 3rd Person** adds your own box while the camera is behind you, **Show Eye Line** and **Show Look Line** annotate every box, and **Hitbox Indicator** recolors the box under your crosshair with **Indicator Active Color** / **Indicator Default Color**. The highlight follows the game's own crosshair verdict, so an entity lights up only when the game itself says it is within your allowed attack distance (3 blocks in survival, 5 in creative); when that verdict is unavailable the indicator falls back to a 3-block reach measured from your own box.
- Boxes hidden behind solid blocks are culled, so a wall stops an entity's box from showing through it.

## Block Outline

**Block Outline** draws a configurable world-space overlay over the hard-to-see selected-block border. It only follows the block currently under the crosshair and is entirely client-side.

- **Outline**, **Outline Color**, **Outline Opacity** and **Line Thickness** control the 12 block edges. Thickness uses real camera-facing geometry above the hairline setting, so it works on Android GLES drivers that ignore native line width, and the corners stay closed and square at every thickness.
- **Fill** adds a translucent block overlay. **Fill Face Only** limits it to the face under the crosshair; otherwise all six faces are drawn. **Fill Color** and **Fill Opacity** are independent from the outline.
- **Rainbow** animates both passes, with **Rainbow Speed** controlling the cycle. **Pulse** smoothly animates their opacity, with a separate **Pulse Speed**.
- Translucent passes actually blend: any pass with **Opacity** below 1 (or an active **Pulse**) renders with an alpha-blended, still depth-tested material, because the vanilla selection material has no blending state and would ignore the alpha. Fully opaque settings keep the vanilla look.
- **Through Walls** switches to a no-depth material when the current game build provides it. It is off by default, so terrain normally occludes the overlay.
- Outline and fill colors are isolated from the game's shader tint in first and third person; the previous game render state is restored after the overlay.

The target is sampled on the client tick instead of resolving the hit result from the render thread, avoiding frame stalls. Settings and keybind state are persisted in `config.json`.

## Jump Circle

Enable **Jump Circle** to show a soft effect at takeoff and landing, including when walking off a block. **Effect Style** offers 13 shapes: Circle, Square, Star, Triangle, Diamond, Pentagon, Hexagon, Octagon, Four Point Star, Six Point Star, Heart, Flower and Gear; **Effect Duration** controls expansion and fade time (0.1–10 seconds); **Effect Color** sets the color and opacity, while **Rainbow** cycles through RGB colors at **Rainbow Speed** (using the selected opacity instead of the selected RGB color).

**Damage Circle** draws a ring slightly larger than Jump Circle's fully expanded ring by default. Choose from the same 13 **Effect Style** shapes, change **Effect Color** and opacity, or enable **Rainbow** and adjust **Rainbow Speed**. The ring follows the entity—even while moving—and travels from the feet to the top of the hitbox, then back down. **Effect Duration** (0.1–10 seconds) controls only how long the ring remains visible and fades. **Effect Speed** (0.25–4) independently controls how quickly it travels up and down, while **Effect Size** (0.5–2.5) adjusts its fixed diameter. **Show Players** and **Show Mobs** independently enable effects on players and mobs you successfully hit; your own damage effect remains enabled. Effects are local-only.

In **Jump Circle**, enable **Persistent** to keep effects visible after they expand instead of fading. For mobile performance, only the most recent 24 effects are retained; disabling the module or changing worlds clears them. Turning Persistent off allows older effects to expire. The effect is depth-tested and visible in third person.

Jump and landing are inferred from vertical movement, not a verified game-side ground event. Automatic jumps and walking off blocks do not depend on button input, but unusual movement, flight, water, bounce effects, jump boosts or partial-block steps may be missed or mistaken for jumps/landings. Rendering depends on the supported Bedrock version's native signatures and materials.

## Hit Range

**Hit Range** is a native version of the red/green ground-circle indicator shown in the *Hit range+* texture pack: it draws a ring at melee reach so you can see exactly where an attack is possible. The circle's height is configurable, so it is no longer limited to the feet.

- There is **no Reach slider and no Auto Reach toggle** any more. The module detects Survival versus Creative every local-player tick from the live Player's game-mode object (validated against its attack vtable), with learned vtable identities and debounced non-attack mode events as compatibility fallbacks. It then uses exactly 3 blocks in Survival or 5 in Creative, and a validated mode switch updates the cached radius immediately — without waiting for an attack. Attack-event labels cannot flip the radius during an arm swing. Old `reach` and `autoReach` configuration keys are ignored and removed on save, so the generic menu cannot recreate the removed controls. **Effect Style** offers the same 13 shapes as Jump Circle. **In Range Color** is green and **Out Of Range Color** is red by default; both pickers also control opacity.
- Green now means **inside the automatic 3/5-block 3D reach + at least one clear line from the eye to an exposed point on the target**, and it is deliberately **camera/crosshair independent**: turning the screen no longer turns a reachable mob red or an unreachable one green. Distance is measured from the eye to each candidate hit point rather than from the feet or a flat horizontal radius, so vertical offsets and narrow visible corners are included. The voxel line-of-sight sampler checks a 5x5 grid plus the closest point on every near-facing face — including the top/bottom face when the player is above or below — and a single clear, in-reach point is enough. A wall that blocks every exposed point stays red, but a cage or support block that hides only part of a target no longer forces red when another visible part can be hit. Voxels overlapping the target's own box are ignored so a supporting/cage block is not mistaken for a wall. The module also reads the game's own `Level::getHitResult()` + `HitResultGetEntity` as an **optional positive-only confirmation**: a `TypeEntity` verdict for a trusted nearby actor can turn that actor green even if the conservative LOS sampler is blocked, but `TypeEntityOutOfRange`, a block/no-hit result or turning the crosshair away can never veto a target that geometry says is hittable from another direction. So the ring can become green **without the crosshair being on the object**, like the accuracy of a crosshair indicator but not limited to the current aim. Targets behind a wall or too far away stay red; targets beside or behind the player are still eligible when they are inside reach.
- **Ring Level** picks where the circle is drawn: **Feet** (the original ground ring, default), **Middle** (the centre of each actor's collision box) or **Head** (its top). The choice is saved with the module config and applies to both your ring and every target ring; each target uses its own hitbox, so tall mobs get a head-level ring at their own head. **Ring Height Offset** is an optional `-2..2` block fine adjustment on top of that level, and **Line Width** sets the ring thickness. Changing the level changes only the drawn height — never reach, colour or the hittability verdict — and takes effect on the next client tick without rebuilding the stable horizontal centres.
- Your ring turns green when **any** eligible target is hittable; each target ring turns green only for its own hittable target. **Show Targets** draws the same ring around up to eight nearby enemies; out-of-range or hidden rings remain red. **Show Players** and **Show Mobs** choose which groups get a ring, and **Show Self** hides your own ring while keeping the target rings.
- Attack frames keep the rings stable: the radius is taken from the last client tick, centres are clamped against knockback-sized jumps, a brief green dwell suppresses one-frame flicker, and a hit-frame nearby-actor miss holds the last stable target ring instead of dropping it. A confirmed attack never overrides the range/LOS verdict or flashes a false green. **See Through** switches to a no-depth material when the game build provides one; otherwise the ring is depth-tested and terrain occludes it normally. All rings are local-only and never send anything to the server.

When the native solid-block signature is unavailable, the module fails closed to red rather than guessing visibility through walls; even a `TypeEntity` confirmation is ignored unless the native occlusion signature is available. Both hit-result signatures are optional too: without them, the camera-independent geometry remains the sole verdict. Nearby actors are sampled on the client tick; self and target rings are interpolated from their last stable position samples. World changes, pauses and disabling the module clear the overlay.

## Inventory HUD

Shows the 27 slots of your inventory grid on the HUD without opening the inventory. Under **Details** you can toggle **Stack Count** and **Durability Bar**, **Number Text** changes the size and color of the stack counts, and **Slot Background** (on by default) draws a cell behind every slot — empty ones included — so the grid reads like the inventory screen. **Background Color** and **Background Opacity** style those cells.

The module owns a single HUD Editor element, **Inventory Grid**. Armor and the offhand are no longer part of it — they live in the separate **Armor** module below.

## Armor

**Armor** is its own module: it draws your helmet, chestplate, leggings, boots and the offhand item on the HUD, with or without Inventory HUD enabled. It has its own toggle, keybind, settings and HUD Editor element (**Armor & Offhand**), so it can be placed anywhere on screen independently of the inventory grid.

- **Offhand Slot**, **Right Hand**, **Stack Count** and **Durability Bar** under **Details** control what is drawn. Like the vanilla inventory, counts are shown only for visible stacks larger than one, and bars only for damaged, damageable items. Enable **Right Hand** to see the count of the stack you are carrying. Count text shrinks when needed to fit small slots.
- **Armor Durability Numbers** is on by default and displays each piece's remaining/maximum durability (for example, `220/363`), including fully repaired armor. It works independently of the durability bars, and its labels are part of the armor element.
- **Slot Background** (on by default) draws a cell behind every armor and offhand slot — empty ones included — so the column reads like the inventory screen. **Background Color** and **Background Opacity** style those cells.
- **Horizontal Layout** lays the five slots out in a row instead of a column.

Configs saved while armor was still an Inventory HUD option are migrated automatically: the new module inherits the position, size and style you had, and it starts enabled only if **Armor & Offhand** was on.

## Crosshair

**Crosshair** replaces the game's own crosshair with one of 30 shapes drawn at the exact screen center. The **Style** picker is grouped by how the shape reads on screen:

- **Marks** — Dot, Plus, X, T Shape, T Shape Down, Chevron, Arrow, Star
- **Gapped crosses** — Cross, Cross Dot, Cross X, Vertical, Horizontal
- **Rings** — Circle, Circle Dot, Circle Cross, Ring Ticks, Broken Ring, Target
- **Boxes** — Square, Square Dot, Diamond, Triangle, Brackets, Brackets Dot, Grid, Square Plus Dot
- **Reticles** — Scope, Mil Dots, Converge

Every shape shares the same controls: **Scale** and **Thickness** set the size and the line weight, **Color** plus **Opacity** style it, and **Outline** adds a dark back-pass so bright skies and sand stay readable. **Rgb** animates the hue through the whole wheel with **Rgb Speed** controlling the cycle. **Indicator** recolors the crosshair (with **Indicator Color**) while you are aiming at a mob or another player — the hit test lives in this module, so it works without enabling Hitbox. **Show Third Person** also draws the overlay while the camera is behind or in front of you; it is off by default, like vanilla.

Selecting **Vanilla** gives the crosshair back to the game: the module then only tints the game's own crosshair when the indicator fires (and, on builds that cannot be tinted in place, briefly swaps it for a same-shaped overlay), so exactly one crosshair is ever on screen. New styles are always appended to the picker, so configs saved by an older version keep drawing the same shape.

## Wings

The **Wings** module renders animated 3D wings on your back that flap, idle and glide with your movement. Open the module's **Wing Style** selector to choose a shape:

- **Dragon** — the default: a broad bone-framed membrane wing
- **Angel** — layered white primaries with gold tips
- **Demon** — black bones with a glowing blood-red membrane
- **Bat** — a small, dark violet membrane wing
- **Butterfly** — rounded pink and blue lobes
- **Phoenix** — long fiery orange primaries
- **Fairy** — small translucent cyan/pink wings
- **Demon Wings** — larger black-framed crimson wing with a glow aura
- **Vampire Bat** — a narrower crimson membrane with deeper fingers
- **Red Bat** — the shortest, most saturated bat wing

**Motion:** the idle → flap → glide transitions are continuous ramps. Speeds measured from the player's tick-quantised AABB are low-pass filtered, the blend weights ease toward their targets with a real time constant, and the render thread lerps them between the last two ticks by the partial-tick fraction. A vanilla jump no longer flips the pose (idle → flap → glide → idle) in one 50 ms tick, which used to pop the wings by tens of degrees in a single frame. Short hops never enter the spread glide pose; gliding needs a sustained descent. The wing anchor is interpolated from the last two AABB samples the same way the game interpolates the player mesh, using the same sample history as Hitbox, so walking and jumping stay smooth at any frame rate. `tests/wings_patch_test.cpp` drives a 60 fps jump through `WingsModule::boneAnglesAt()` and asserts the shoulder angle never jumps more than 6°/frame (it was ~36°/frame before this fix).

![Wing pose continuity before and after](docs/wings-animation-smoothness.png)

*Shoulder angle over one jump: the old 0/1 pose switch produced a one-frame
pop; the continuous blend stays within the natural flap speed.*

The wings are a world-space overlay (a `RenderLevel` hook + tessellator); they never touch skin memory and only appear from a third-person point of view. They are drawn with a depth-tested game material, so your body correctly occludes them when the camera swings in front of you, and the side facing the camera is auto-selected: the bright membrane from behind, a darker shadowed underside from the front. Every style is one continuous membrane instead of a chain of boxes: an articulated arm (shoulder, elbow, wrist) is bent into a smooth leading edge, and a cambered sail hangs off it with a swept, scalloped trailing edge, finger struts, a spar and wing-tip claw, a shoulder fairing and — on the feathered styles — three overlapping rows of quills. The sheet ripples while you flap and goes taut while you glide, and it is shaded per face with a headlight plus a sky lift so it keeps its volume from every angle.

![Wings before and after](docs/wings-before-after.png)

*Top row: the old per-bone box renderer. Bottom row: the membrane wing
(Dragon, Angel, Demon).*

Developers can preview every style offline with `./scripts/gen_wings_preview.sh`, which writes a pose sheet, a close-up and a showcase of all styles to `build/wings-preview/`. The geometry is pure C++ (`src/modules/visual/wings_design.hpp` + `wings_surface.hpp`), so the preview and `tests/wings_shape_test.cpp` rasterize/assert exactly what the game draws.

## Hit Sound

The **Hit Sound** module plays a custom sound of your choice every time you land a melee hit on a mob or another player.

1. Put sound files (`.wav`, `.ogg`, `.mp3`, `.m4a` or `.flac` — ideally short one-shot effects; a `Sample Hit.wav` is generated for you on first launch) into the `hitsounds` folder next to your `config.json` (`<mod config dir>/hitsounds`, created automatically on first launch).
2. (Re)launch the game, open the BedrockToolsPlus mod menu and enable **Hit Sound**.
3. Pick a file in the module's **Sound** selector — every audio file in the folder shows up there. Choose `None` to keep the vanilla behavior. The **Volume** slider sets how loud the sound plays.

The sound is a purely client-side overlay: the victim's own hurt sound is not cancelled or replaced, and nothing is sent to the server. Files whose names contain a comma are ignored (the menu picker cannot represent them), and sounds that fail to decode on your device are simply skipped.

## Click Limiter

The **Click Limiter** module caps how fast your presses reach the game, so a mouse or a touchscreen that reports more clicks per second than a human could produce stops being visible in what you do. It draws nothing: there is no CPS counter and no on-screen feedback, it works purely in the background.

Presses are paced in **three independent budgets**, each with its own toggle and its own CPS slider (1–30):

- **Attack** (12 CPS by default) — melee hits.
- **Use** (15 CPS by default) — using the held item: placing a block, eating, drawing a bow, throwing, interacting with a block or entity, and starting to build.
- **Break** (15 CPS by default) — starting to destroy a block.

A press that arrives before its budget's next slot is **dropped, not delayed**. Nothing is queued and replayed later, so what you see in game is exactly what the limiter let through, and a burst never catches up on itself.

**Jitter Percent** (0–100, 25 by default) randomizes the gap between two allowed presses so the pacing is not a metronome. Jitter can only ever *lengthen* a gap, never shorten it, which means the CPS you set is a ceiling rather than an average — at 25% the real rate sits between the set value and about 80% of it, and at 100% between the set value and half of it. Set it to 0 for an exact interval if you want the configured number to be the real one, at the cost of a perfectly regular rhythm.

### Hold-to-break

Holding a block down makes the game call `continueDestroyBlock` itself, up to once per tick (20 times a second), which is faster than any Break setting above 20 CPS would allow. Limiting that repeat is not a click budget: it needs a hook on a function no click passes through, reached by a **vtable slot number**.

That slot is deliberately still inert in `src/core/memory/Signatures.cpp`. A wrong slot number does not give a wrong value — it makes the game jump into whatever else sits at that index and crash, so it is only filled in once it has been read out of the exact `libminecraftpe.so` being targeted, and cross-checked against the slots the SDK already commits to (`VTable::GameModeUseItem == 12`, attack at 16). `scripts/find_clicklimiter_vtable.py` does that derivation and refuses to print anything to paste when the cross-check fails; `tools/click_limiter_colab.ipynb` runs it in Google Colab against a library too large to keep in the repository.

Until then the **Hold Break Cps** slider is saved and shown but has no effect, and the Break budget still limits every *new* break you start.

### Relationship to upstream's CPS Limiter

The upstream project this fork synchronizes offsets from, [QYCottage/BedrockTools](https://github.com/QYCottage/BedrockTools), ships its own `CpsLimiterModule` ("CPS Limiter", *limits left and right mouse clicks before they reach Minecraft*). Like the rest of the upstream modules it is **not** included in this fork, and Click Limiter is not a port of it — the two work at different levels:

- Upstream limits **mouse buttons**, by returning `true` from `Module::onMouseEvent`. `Runtime::wireEvents()` turns that into a cancelled `MouseInputEvent`, which the preloader's mouse callback returns as *consumed* — and a consumed mouse event is suppressed for the whole game, **menus and UI included**. It also cannot tell attacking a mob from breaking a block, because both are the left button.
- Click Limiter limits **game actions**, one level down at the `GameMode` detours, so only presses that would actually do something in the world are paced. UI input never reaches those detours and is therefore never affected, and attack / use / break get separate budgets because they are different actions rather than two mouse buttons.

If upstream modules are ever synced into this fork, do not enable both: they would pace the same click twice, and the button-level one would still swallow UI clicks.

### Game builds

The three click budgets need no field offsets and no vtable slots — they sit on the same byte-pattern-resolved functions the rest of the mod already hooks — so they work on every build the pack supports. Only the hold-to-break path above is build-specific, which is why it is the part that stays off until it has been read from a concrete library.

## Chest Stealer

Shipped as its own `ChestStealer.levipack` (entry `libChestStealer.so`); it is not included in `BedrockToolsPlus.levipack` and does not appear in that pack's module list. Install it from LeviLauncher's mod manager like any other pack — alongside BedrockToolsPlus if you want both.

**Chest Stealer** empties the storage container you open into your inventory, one stack at a time, using the game's own quick-move (the same "auto place" a shift-click runs) instead of hand-built packets.

- On a **dedicated server** the chest is usually opened by the server, not by your own click, so nothing identifies the block. The module then asks the screen itself — through the same byte-pattern lookups it reads and moves stacks with, never through a version-specific offset — whether it really binds a container grid, and runs under the 54-slot defensive cap if it does. A screen that is not a container (crafting table, anvil, trade screen) answers that question with the game's own "no such collection" object and is left alone.
- A session otherwise starts when **you** use a storage block — chest, trapped chest, copper chest, ender chest, barrel, shulker box, hopper, dispenser or dropper — and the container screen that follows belongs to that block. Your own inventory, a crafting table, an anvil or a villager trade screen is never touched, and entity containers (chest boats, minecart chests) are left alone because they never go through a block interaction.
- **Blocks**, **Armor**, **Tools & Weapons** and **Other** are independent toggles (all on by default), so any combination can be taken. **Delay** (1–1000 ms, 50 ms by default — one game tick) paces the moves; raise it on servers that rate-limit inventory transactions.
- **Best Armor Only** (on by default) takes only the strongest piece of each armor slot: material first (leather … netherite, with an addon's own set ranking above the vanilla ones), then total durability, then the durability left. What a container showed and what it already handed over is remembered per container (its position and dimension), so reopening the same chest does not work its way down the leftovers — only a genuinely stronger find is taken. **Armor Upgrade Only** (off by default) additionally leaves behind anything that is not better than what you are already wearing. The worn set is read through the equipment component the Armor HUD already uses, so the comparison works on every build; when the armor container cannot be read at all, the rule leaves armor alone instead of treating "no answer" as "wearing nothing" and taking everything.
- A floating keycap toggles the module from the HUD, so it can be switched off before opening a chest you do not want emptied; see [On-screen buttons](#on-screen-buttons).
- **Auto Close** (on by default) closes the container once no item of the enabled categories is left. It asks the game's own container manager to close the screen first; that path is offset-derived, so on a build it was not read from the Back key takes over. The key goes to `MainActivity.nativeKeyHandler()` — the game's own key entry point, the one `Activity.dispatchKeyEvent()` itself calls — which is a native method and therefore usable from the game update thread, where a finished session asks to close. On Android's UI thread the full `dispatchKeyEvent()` path is preferred so the launcher's own override still sees the event. Nothing in either route reads an offset or calls a vtable slot.

### Game builds

Field offsets and vtable slot numbers are read out of one specific `libminecraftpe.so`. On another build the same number points at something else — and while *reading* a wrong offset only gives a wrong value, *calling* a wrong vtable slot jumps into whatever sits there and takes the game down. Chest Stealer therefore checks which build is running (`include/bedrocktools/sdk/GameBuild.hpp`) and only uses the layout-derived paths on a build whose layout was actually read, currently **1.26.60.x**. Every deduced code pointer is additionally required to be an executable address inside the game library before it is called.

On any other build — including **1.26.66** — the module runs in a reduced mode instead of guessing:

| | 1.26.60.x | other builds (e.g. 1.26.66) |
|---|---|---|
| Container size from the game's manager/model | yes | not read (no manager, model or map access) |
| Slot bound | game's size, intersected with the block you opened | the block you opened only |
| Server-opened / virtual screens with no block | allowed, bounded | allowed, bounded — the screen is asked whether it binds the container grid, with no offset involved |
| Moving stacks (quick-move) and reading them | yes | yes — these are byte-pattern lookups, not offsets |
| Durability in the armor comparison | yes | unknown (material and names still apply) |
| Worn armor for **Armor Upgrade Only** | read from the equipment component | read the same way — the component is found by type, and the container walk checks its own bounds and stride |
| Auto Close | game's own container manager | Back key into the game's own key handler |

### Reading the log when nothing happens

Everything the module decides is logged under the `ChestStealer` tag, so "it does nothing on servers" can be read instead of guessed:

```
adb logcat -s ChestStealer
```

| Line | When it appears | What it tells you |
|---|---|---|
| `armed: used storage block X Y Z …` | you right-clicked a storage block and the client ran its own interaction | the local path works. **No such line before a chest opens on a server means the server sent the screen itself** — there was no local interaction to arm the session |
| `session: build … slots=N exact=… local block=… identified=…` | a session started | which build was detected, how many slots it may touch and whether that bound is proven |
| `no session: <reason> \| build … armed=… local block slots=… manager bound=… native entry points=…` | a container screen was turned away | the exact gate that fired — see below |
| `session end: … moves requested=R applied=A slots refused in a row=…` | the session finished | `R > 0, A = 0` means the module did its part and the **server refused every transfer**; that is a different problem from a session that never started |

The reasons a screen is turned away:

| Reason | Meaning |
|---|---|
| `module is off` | the toggle is off |
| `another session is already running` | a second screen opened on top of the first |
| `screen event carried no controller` | the game handed over no controller |
| `manager holds no container collection: not the block that was used` | the screen that opened is not the block you clicked |
| `server/virtual screen on an unverified build shows no container grid (or the container is empty)` | the screen is not a storage container at all (or it is empty, which costs nothing to skip) |
| `manager holds no container collection and no block identified the screen` | not a storage container at all (crafting table, anvil, trade screen) |
| `slot bound worked out to zero` | every bound that applied came out empty |

Each session also logs the detected build and the slot bound, so a report of "it crashed" or "it does nothing" can be read instead of guessed. Supporting a new build properly means re-deriving the offsets for it and adding it to `kContainerAbiVerifiedBuilds` — listing a version in `levimod.json` does not make its layout verified.

Limits worth knowing: every move is a *request*. The server decides whether it happens, so the module only treats a move as done when the container actually changed, skips a slot that refused, and ends the session once every matching slot has refused. The number of slots it touches is bounded by the container size the game reports when it can be read, and by a conservative cap when it cannot. Nothing is taken while the module is disabled, and closing the screen yourself ends the session immediately.

The module's logic (categories, armor comparison and memory, bounded scanning, refusal handling, the Auto Close order and the reduced mode on an unverified build) is covered by `tests/cheststealer_test.cpp`, the build gate and memory guards by `tests/gamebuild_test.cpp`, and the Android key fallback by `tests/keyinjection_test.cpp`. Both run on the host; the native offsets they stand on still need a check against your game build.

## Auto Armor

Shipped as its own `AutoArmor.levipack` (entry `libAutoArmor.so`). It equips the best helmet, chestplate, leggings and boots it can find in your hotbar and inventory, and — when you ask it to — clears away the pieces that lost the comparison.

- Equipping works both from the open inventory screen, through the game's own swap, and from the closed-screen hotbar path. Elytra, carved pumpkins and anything carrying Curse of Binding are left alone, and a piece below **Min Durability** is not worn.
- A floating keycap toggles the module from the HUD; see [On-screen buttons](#on-screen-buttons).
- **Clean Up Armor** (off by default) is the chest-raid companion: with a storage screen open, every armor piece that is clearly beaten by what you already wear is put **back into that open container**, so a chest run ends with the best set worn and no leftovers filling your inventory. The piece an upgrade just took off goes the same way.

### What Clean Up Armor will and will not give away

The rule is deliberately narrow — it hands items away, so every doubt resolves towards keeping them.

| Guard | Behaviour |
|---|---|
| Only with a container open | It runs only on a storage screen that is open in front of you. With no screen, or on your own inventory, nothing is ever disposed of. |
| Only this session's armor | By default (**Disposal Scope** = `This Chest Only`) only pieces that arrived during this visit — Chest Stealer's loot, armor you picked up yourself, plus the piece an upgrade just removed — may go. Armor you brought with you is never touched, and identical copies are counted, so if you walk in with two diamond chestplates and loot a third, only the third is in scope. Switch to `Any Weaker` to let it consider your whole inventory. |
| Only a clear loss | The worn piece must beat the candidate by a real margin, not the hair's breadth that decides an upgrade. A near-tie is kept as a spare. |
| Enchantments win | **Keep Enchanted Armor** (on by default) keeps anything with Mending, Thorns or Protection III and above, whatever its score. |
| Only armor | Only a wearable armor piece is ever disposed of. Elytra, pumpkins, tools and blocks are not this rule's business. |
| An unreadable worn set stops it | If the armor you are wearing cannot be read, nothing is given away — "no answer" never becomes "wearing nothing". |
| A full chest stops it | With no free slot in the open container the piece stays in your inventory. The game answers "this slot is empty" and "there is no such slot" with the same object, so a slot is only used once it is proven to be inside the grid — an unproven one counts as full. |
| Nothing is dropped on the ground | Phase 1 only moves items into the open container, using the game's own place/take calls. A true ground drop needs a vtable slot that has not been read from a real build, so it is not guessed. |

It works on every storage screen, not only the ones whose container manager happens to be the base class: the screen is identified by the UI collections it actually carries rather than by its manager's exact subclass. One piece moves per tick, weakest first, and a piece the equip path is about to wear is skipped.

"Arrived during this visit" is answered by Auto Armor itself: the first tick with a storage screen open records what you were already carrying, and anything beyond that record arrived here. That matters because the packs are separate libraries — `AutoArmor.levipack` and `ChestStealer.levipack` each carry their own copy of the shared ledger, so what Chest Stealer notes down is not visible to Auto Armor when the two are installed side by side. Deciding from its own observation also covers the armor you picked up by hand, which no ledger ever hears about. A piece Auto Armor hands back is immediately counted as yours again, so if Chest Stealer takes it out once more the two do not pass it between them; inside the combined build the shared ledger (`include/bedrocktools/sdk/ArmorLedger.hpp`) stops that on the other side too.

The decision rules, the selection order and the ledger are covered on the host by `tests/autoarmor_test.cpp` and `tests/armorledger_test.cpp`. The shared on-screen keycap is covered by `tests/overlaytoggle_test.cpp`.

## Sodium

The **Sodium** module is a native performance module: it removes draw calls the game would spend on actors nobody can see. It is *not* the Java Edition Sodium mod (Bedrock's renderer cannot be replaced from a client module) and it makes no FPS promise.

- **Entity Culling** is the master switch. The module hooks `ActorRenderDispatcher::render` — the entry every entity and block-entity model (chests, signs, conduits, chalkboards) is drawn through — and skips the call when the actor is outside the view (**Entity Culling Frustum**), farther away than **Entity Culling Distance** blocks, or hidden behind solid blocks (**Occlusion Culling**, off by default).
- **Entity Culling Players** opts other players into distance and occlusion culling. It is off by default because a player behind a wall still has a name tag that shows through it.
- **Entity Culling Budget** caps how many actors one frame may draw. Once a frame has drawn that many, anything farther than 24 blocks is skipped until the next frame; actors near the camera and the local player are always drawn. `0` (the default) means no limit.
- **Auto Performance** watches the frame rate and, while it stays under **Auto Fps Threshold** (40 by default), shortens the entity distance step by step — down to 30 % of your setting, never below 24 blocks — and at the lowest levels applies a 48-actor budget. It gives the detail back two seconds after the frame rate recovers. It is off by default, and the time **Fps Cap** itself waits is not counted as lag.
- **Disable V Sync** removes the frame-rate cap for the game surface (more frames, more heat and battery use).
- **Fps Cap** caps the frame rate of the game surface (`0` = off). A phone that runs flat out heats up and throttles, which is what a cap avoids; it is independent of **Disable V Sync**, so a cap of 60 with V-Sync removed holds 60 on a 120 Hz screen.
- **Particle Density** sets the share of the particles that is drawn (`100` = all of them, the default; `0` = none). Both particle engines are handed a list of what to draw and only read it, so the module copies the particles it keeps into a buffer of its own and draws those: the game's memory is never written, the same particles are kept every frame (nothing flickers), and a list that does not have the expected shape is drawn in full. This option hooks two functions beyond the ones the module was built around (the two particle render passes); it was derived from the 1.26.x `libminecraftpe.so` and is the one part of Sodium that has not been tried on a device yet.

Every option fails safe: the local player, anything within 3 blocks of the camera, an actor or camera the module cannot read, and a missing signature are all left to the game. **Occlusion Culling** samples points on the actor's box, so an actor visible only through a very narrow gap can be hidden; keep it off if you notice that.

The module is also built on its own as `Sodium.levipack` for players who only want this one; it is the same module with its own `/sdcard/games/Sodium/config.json`.

## System Requirements

- Android 9 or newer
- 64-bit ARM device (`arm64-v8a`)
- [LeviLauncher](https://github.com/LiteLDev/LeviLaunchroid)
- Minecraft Bedrock **1.26.60.x** — the build the offsets and signatures were derived from. `levimod.json` also declares **1.26.66.x**: the mod loads there, and Chest Stealer degrades to its reduced mode (see above) instead of calling into a layout nobody verified. Other modules still use 1.26.60 offsets on such a build and may misbehave

## Installation

1. Install LeviLauncher.
2. Download the latest `BedrockToolsPlus.levipack` release, and any standalone pack you want (for example `ChestStealer.levipack`).
3. Import the package(s) from LeviLauncher's mod manager and enable them.
4. Launch Minecraft through LeviLauncher.

## Development Setup

Requirements:

- Android NDK r28c
- xmake
- Python 3

Build for Android ARM64:

```sh
xmake f -y -p android -a arm64-v8a -m release --ndk=/path/to/android-ndk-r28c
xmake -y
```

The release build produces `libBedrockToolsPlus.so` and `BedrockToolsPlus.levipack` in the xmake target directory, plus one `.so` and one `.levipack` per standalone target (`ChestStealer`, `AutoBow`, `AutoArmor`, `BetterF3`, `TrajectoryPreview`, `ItemHighlighter`, `ImmersivePortals`). Build a single one with `xmake -y ChestStealer`.

Public SDK headers are under `include/bedrocktools`. Shared runtime code lives under `src/core`, while features are kept under `src/modules` by category. Minecraft signatures and offsets are version-specific, so those are the main pieces that normally need updating for a new game build.

Example event subscription from another native mod:

```cpp
#include <bedrocktools/BedrockToolsPlus.hpp>

bedrocktools::events::RuntimeListener<bedrocktools::events::LocalPlayerTickEvent> listener(
    [](auto& event) {
        if (!event.player) return;
        auto position = event.player->position();
    }
);
```

## Contributing

Pull requests are highly appreciated. Keep changes focused, preserve the existing project structure, and test changes against the intended Minecraft version before submitting them.

## Usage Guidelines

Do not use LeviLauncher or BedrockToolsPlus to violate Mojang or Microsoft's user agreements.

**Disclaimer:** The authors and contributors of BedrockToolsPlus and LeviLauncher are not responsible for bans, damages, or issues arising from the use of this software. Use it at your own risk and in accordance with Minecraft's terms of service.

## Credits & Acknowledgements

BedrockToolsPlus is made by [RadiantByte](https://github.com/RadiantByte) and maintained by VENOM P2 GM.

Special thanks to [dreamguxiang](https://github.com/dreamguxiang) for helping make this mod possible.

Motion blur module based on [mcpelauncher-motion-blur](https://github.com/CrackedMatter/mcpelauncher-motion-blur) by [CrackedMatter](https://github.com/CrackedMatter).

Thanks to [Kashifro](https://github.com/Kashifro) for the Shulker Preview and Tablist modules.

Built for [LeviLauncher](https://github.com/LiteLDev/LeviLaunchroid).

## Contact

Discord: [discord.gg/rMgdpTFFVg](https://discord.gg/rMgdpTFFVg)

**Report Issues:** Open an issue in this GitHub repository.

## License

BedrockToolsPlus is licensed under the [GNU General Public License v3.0](LICENSE).
