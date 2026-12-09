# BedrockToolsPlus

## Upstream synchronization

Signature patterns and the SDK offsets used by modules retained in Plus are synchronized with [QYCottage/BedrockTools](https://github.com/QYCottage/BedrockTools) at `6994a1f161b5b624ef55388ec1f782e0d5a1817b` (v1.5.15, Minecraft Bedrock `1.26.70.X`). These are upstream-published values, not independently verified against a local 26.70 game binary; offsets for upstream-only modules are not imported. Plus-specific layouts and interaction hooks remain independent. Container-manager offsets and vtable slots are verified only for `1.26.60.X`, so the 26.70 ABI gate stays closed. Upstream modules and their overlay bridge are not included; Plus branding, resources, configuration migration, and build optimizations are retained. The upstream MIT notice is preserved in `LICENSE.upstream`; the Plus license remains in `LICENSE`.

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

**Misc:** Hit Sound, CommentKey, Command Hotkey

**Combat:** Aim Assist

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
| `AimAssist.levipack` | Aim Assist |

A standalone pack carries only the hooks its own module needs, keeps its settings in its own `config.json` (for example `/sdcard/games/ChestStealer/config.json`), and shows up as its own entry in the launcher's mod list — it does not add anything to the BedrockToolsPlus menu.

`Sodium.levipack` and `AimAssist.levipack` are built the same way, with one difference: Sodium and Aim Assist are also modules of `BedrockToolsPlus.levipack`, so those packs are the same modules for players who only want that one.

### On-screen buttons

**Auto Armor**, **Chest Stealer**, **Auto Bow** and **Aim Assist** each draw a floating keycap, the way Better F3 does, because none of them has an overlay of its own: without a button the only way to switch one off mid-game is to leave the world and open the mod menu. Tapping it toggles the module; the keycap is grey while the module is off and green while it is on, so the state can be read at a glance. Each one carries its own glyph (a chestplate, a chest, a bow, a crosshair) so three installed packs are told apart, and each can be moved in the HUD Editor or hidden with its **Show Screen Button** setting (on by default).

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

On any other build — including **1.26.66** and **1.26.70** — the module runs in a reduced mode instead of guessing:

| | 1.26.60.x | other builds (e.g. 1.26.66 or 1.26.70) |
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
- **Clean Up Armor** (off by default) disposes of leftover armor. Every piece that is clearly beaten by what you already wear is put **back into that open container**, so a chest run ends with the best set worn and no leftovers filling your inventory. The piece an upgrade just took off goes the same way. Clean Up hands pieces to a container and nothing else — it has no drop option.
- **Drop Armor On Ground** (off by default) is a feature of its own, not a mode of Clean Up Armor. Switch it on by itself — Clean Up can stay off — and open your own inventory screen: Auto Armor first equips the strongest armor, then drops inventory pieces that are **weaker than or equal to** the newly worn set as real world items. **Drop Delay** (`0..2000` ms, default `0`) controls the speed independently of Equip Delay. Neither switch turns the other on, and nothing is ever dropped unless this one was enabled.

### What Clean Up Armor will and will not give away

The rule is deliberately narrow — it hands items away, so every doubt resolves towards keeping them.

| Guard | Behaviour |
|---|---|
| Only with a container open | Clean Up runs only on a storage screen that is open in front of you; your own inventory screen is never touched by it. The inventory screen is the ground drop's business, not Clean Up's. |
| Only this session's armor | Applies to `Open Container`. By default (**Disposal Scope** = `This Chest Only`) only pieces that arrived during this visit — Chest Stealer's loot, armor you picked up yourself, plus the piece an upgrade just removed — may go. Armor you brought with you is never touched, and identical copies are counted, so if you walk in with two diamond chestplates and loot a third, only the third is in scope. Switch to `Any Weaker` to let it consider your whole inventory. |
| Only a clear loss | Applies to `Open Container`. The worn piece must beat the candidate by a real margin, not the hair's breadth that decides an upgrade. A near-tie is kept as a spare. |
| Enchantments win | Applies to `Open Container`. **Keep Enchanted Armor** (on by default) keeps anything with Mending, Thorns or Protection III and above, whatever its score. |
| Only armor | Only a wearable armor piece is ever disposed of. Elytra, pumpkins, tools and blocks are not this rule's business. |
| An unreadable worn set stops it | If the armor you are wearing cannot be read, nothing is given away — "no answer" never becomes "wearing nothing". |
| A full chest stops it | With `Open Container` and no free slot in the open container the piece stays in your inventory. The game answers "this slot is empty" and "there is no such slot" with the same object, so a slot is only used once it is proven to be inside the grid — an unproven one counts as full. |
| A verified drop only | `Drop On Ground` uses `ContainerManagerController::handleDrop` (vtable slot 23), the same transfer the game's own drop gesture builds. It is the one call in this module no signature covers. The module must already have read the source through that manager's table, and an absent or aliased drop slot is refused. The concrete base and crafting wrappers are checked offline against the supported AArch64 library; subclass overrides remain usable on stripped builds. |
| Equipping finishes first | From your own inventory screen, every pending upgrade is completed before dropping starts. A failed or temporarily blocked upgrade also keeps the drop waiting. |
| Only weaker or equal pieces go | The ground drop takes leftover pieces whose score is no higher than the newly worn piece in that armor slot. Equal duplicates go; a better piece that cannot be equipped is kept. `Disposal Scope` and `Clean Up Armor` do not apply. Weakest first. |

It works on every storage screen, not only the ones whose container manager happens to be the base class: the screen is identified by the UI collections it actually carries rather than by its manager's exact subclass. One piece moves per tick, weakest first, and a piece the equip path is about to wear is skipped.

"Arrived during this visit" is answered by Auto Armor itself: the first tick with a storage screen open records what you were already carrying, and anything beyond that record arrived here. That matters because the packs are separate libraries — `AutoArmor.levipack` and `ChestStealer.levipack` each carry their own copy of the shared ledger, so what Chest Stealer notes down is not visible to Auto Armor when the two are installed side by side. Deciding from its own observation also covers the armor you picked up by hand, which no ledger ever hears about. A piece Auto Armor hands back is immediately counted as yours again, so if Chest Stealer takes it out once more the two do not pass it between them; inside the combined build the shared ledger (`include/bedrocktools/sdk/ArmorLedger.hpp`) stops that on the other side too.

The decision rules, the selection order and the ledger are covered on the host by `tests/autoarmor_test.cpp` and `tests/armorledger_test.cpp`. The shared on-screen keycap is covered by `tests/overlaytoggle_test.cpp`.

## Aim Assist

Aim Assist gently pulls the crosshair toward the best nearby player or mob inside a cone around where you are already looking — widenable all the way to a full 360-degree circle — a partial correction, not a lock-on. Each frame it applies only **Strength** (default 0.35) of the remaining angle through the same `applyTurnDelta` path Auto Bow uses, frame-rate independently and capped at 20 degrees per tick. The applied turn is velocity- and acceleration-smoothed: a jerk-limited (S-curve) ramp with a braking curve into the target, where the acceleration and jerk limits grow with Strength — so even Strength 1.0 eases up to speed and settles smoothly over a few frames instead of snapping. It is in the main pack and as the standalone `AimAssist.levipack` (config at `/sdcard/games/AimAssist/config.json`, with the usual floating keycap).

- **Target Mode / Priority / Aim Point** pick who it helps with and where on their box: players, mobs or both; nearest to the crosshair or nearest in distance; head, body or feet. The current target is sticky, so the assist does not flicker between two equally close targets.
- **Range** (default 6 blocks, 2-32) and **FOV Angle** (default 30 degrees, 5-360) bound where it engages; at 180 degrees or more the cone includes targets beside and behind you, and 360 is a full circle (Crosshair priority still prefers targets ahead). **Require Line Of Sight** and **Ignore Invisible** filter blocked and hidden targets, and a 0.25-degree deadzone stops jitter once converged.
- **Activation** decides when: **Always**, **While Attacking** (for 0.3 s after a swing), or **While Holding Attack** (primary mouse button held). Turning off **Assist Pitch** leaves the vertical aim entirely to you, and **Predict Movement** adds a one-tick lead on a strafing target.
- Do not run it together with Auto Bow on the same target: Auto Bow fully locks while a bow is drawn (with gravity compensation), and both would steer the camera. Aim Assist's short default range keeps it out of a distant bow fight.
- The eleven signatures it needs come from the shared pattern table. `scripts/verify_aimassist_signatures.py` and `tools/aimassist_colab_verify.ipynb` check whether they occur in a supplied `libminecraftpe.so`; a match is not proof of ABI correctness or in-game behavior. The saved 2026-12-08 result in `docs/aimassist-ar.md` is historical evidence for the earlier 1.26.60.X pattern set, not validation of this branch's 1.26.70.X-updated table, which has not been checked against a local 1.26.70 binary.

## Sodium

The **Sodium** module is a native performance module: it removes draw calls the game would spend on actors nobody can see. It is *not* the Java Edition Sodium mod (Bedrock's renderer cannot be replaced from a client module) and it makes no FPS promise.

- **Entity Culling** is the master switch. The module hooks `ActorRenderDispatcher::render` — the function body every overload of it ends up in, so the world's entity pass (mobs, animals, dropped items) and the player, skull and book renderers all pass through it — and skips the call when the actor is outside the view (**Entity Culling Frustum**), farther away than **Entity Culling Distance** blocks, or hidden behind solid blocks (**Occlusion Culling**, off by default). The view direction is the one the game's own `LevelRenderer::renderLevel` derives from the camera position and the point the camera looks at, so it is right in first person and in both third-person views.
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
- Minecraft Bedrock **1.26.70.x** — compatibility metadata and upstream signature/offset updates target this line. Plus-specific direct-memory accesses and Android runtime behavior still need in-game validation. Container-manager offsets are verified only for **1.26.60.x**: Chest Stealer uses its reduced, layout-independent mode on 1.26.70, and Auto Armor does not use unverified container-manager hooks.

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

The release build produces `libBedrockToolsPlus.so` and `BedrockToolsPlus.levipack` in the xmake target directory, plus one `.so` and one `.levipack` per standalone target (`ChestStealer`, `AutoBow`, `AimAssist`, `AutoArmor`, `BetterF3`, `TrajectoryPreview`, `ItemHighlighter`, `ImmersivePortals`, `Sodium`). Build a single one with `xmake -y ChestStealer`.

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

### Verifying the ground-drop ABI

Auto Armor's ground drop calls `ContainerManagerController::handleDrop`, the one native call in this project that no byte signature covers. `scripts/verify_handle_drop.py` checks it against a real `libminecraftpe.so`, read-only:

```sh
python3 scripts/verify_handle_drop.py /path/to/libminecraftpe.so --verbose
python3 scripts/verify_handle_drop.py /path/to/libminecraftpe.so --json report.json
python3 scripts/verify_handle_drop.py --selftest   # runs in CI
```

It finds the real primary vtable through RTTI and relocations, rejects RTTI objects that merely point at the same typeinfo, prints every slot, and checks the machine code at slot 23. On the supported build the wrapper tail-calls the shared remove routine, which decodes the 12-byte amount from `x2/x3` as `{tag, value, hasLimit}` at `+0/+4/+8`. Missing symbols are reported as `UNKNOWN`, not as a mismatch. `scripts/verify_manager_vtables.py` also lists every container-manager table and verifies both the base wrapper and the crafting-inventory override. `tools/autoarmor_drop_colab.ipynb` runs the same check in Colab, where the 342 MB library lives on Drive.

The selftest always runs synthetic checks. When `tests/fixtures/fake_manager.so` exists it also exercises the complete ELF/vtable walk; `scripts/run_tests.sh` builds that AArch64 fixture automatically when a cross compiler is available. To rebuild it manually (it is not committed, `*.so` is ignored):

```sh
clang++ --target=aarch64-linux-gnu -shared -fPIC -O2 \
    tests/fixtures/fake_manager_controller.cpp -o tests/fixtures/fake_manager.so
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
