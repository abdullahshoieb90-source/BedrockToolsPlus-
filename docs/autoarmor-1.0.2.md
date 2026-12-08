# Auto Armor 1.0.2 — release notes

`AutoArmor.levipack`, entry `libAutoArmor.so`, Minecraft Bedrock 1.26.60.x.
1.0.2 adds one setting on top of 1.0.1. Settings carry over: an existing config
is read exactly as it was, and a config written before **Drop Delay** existed
reads as `0` — the speed 1.0.1 already had — so nothing changes until the
slider is moved.

---

## New since 1.0.1

### Drop Delay

**Drop Delay** controls the ground-drop speed in milliseconds (`0..2000`). It is
independent of **Equip Delay**: `0` drops as fast as the screen ticks, while a
larger value waits that long after each drop attempt. The default is `0`, so
existing installations keep their previous speed.

It is a setting of **Drop Armor On Ground** and changes nothing about which
pieces are dropped: the strongest armor is still equipped first, and only
pieces weaker than or equal to the worn piece in their slot leave. While the
timer is still running the module holds the next piece back and reports
`waiting for the configured drop delay` in the log.

---

## Also in this pack (1.0.1)

Everything below shipped in 1.0.1 and is unchanged in 1.0.2.

### Clean Up Armor

The chest-raid companion. With a storage screen open, every armor piece that is
clearly beaten by what you already wear is put **back into that open
container** — a chest run now ends with the best set worn and nothing left
filling the inventory. The piece an upgrade just took off goes the same way.
Clean Up has one destination: the open container. It never drops anything —
see [Drop Armor On Ground](#drop-armor-on-ground) for the separate feature that
does.

Off by default. Four settings come with it:

| Setting | Default | What it does |
|---|---|---|
| **Clean Up Armor** | off | The rule itself |
| **Disposal Scope** | `This Chest Only` | `This Chest Only` touches only armor that arrived during this visit; `Any Weaker` considers the whole inventory |
| **Keep Enchanted Armor** | on | Mending, Thorns and Protection III and above are kept whatever they score |

### Drop Armor On Ground

A feature of its own, with its own switch — **not** a mode of Clean Up Armor.
Turn it on and clean up stays exactly the way you left it; turn Clean Up on and
nothing gets dropped unless you also asked for it. Neither implies the other, and
neither can switch the other on.

With **Drop Armor On Ground** on, open your **own inventory screen**. Auto Armor
first equips the strongest armor it can use. After all upgrades finish, inventory
pieces that are **weaker than or equal to** the newly worn piece in their armor
slot leave as real world items — the same `ItemStackRequest` the game builds when
you drag a piece out of the inventory window, so the server validates it exactly
as it validates your own drop. Nothing is written into slot memory and no item is
deleted.

Pieces leave weakest first. Equal duplicates are dropped, but a better piece that
cannot be equipped is kept. A failed or temporarily blocked upgrade also keeps
the drop waiting, and nothing is dropped while something sits on the cursor.
Speed is controlled by [Drop Delay](#drop-delay).

**Off by default**, and it stays off on any config that predates it, so installing
an update never starts throwing armor away. There is no "Disposal Target" radio
any more: it was a drop option living inside Clean Up, which meant the drop could
only be reached by first enabling a container rule. Clean Up now has exactly one
destination and one switch.

It hands items away, so every doubt resolves towards keeping them: nothing runs
without a screen open in front of you, upgrades always finish before the first
drop, an unreadable worn set stops the rule outright, and a piece stronger than
the worn set is never discarded.

The drop is the one call in this module that no signature covers, so it is
guarded by a layout check: `ContainerManagerController::handleDrop` is vtable
slot 23, and the manager must already have answered the collection map, inventory
grid and armor-slot reads through the same table. If the game's table moved, the
piece stays in the inventory.

`scripts/verify_handle_drop.py` checks the concrete AArch64 library, not just the
headers. The verified call passes `ItemTransferAmount` **by value in `x2/x3`**.
Its 12-byte layout is `{tag, value, hasLimit}` at `+0/+4/+8`; the low word of `x2`
is the tag and the high word is the requested value. The module requests the
whole stack with `RequestAmount` and `INT32_MAX`, which the game clamps to the
source stack count. The crafting-inventory override at slot 23 uses the same ABI
and calls the same shared remove routine.

### On-screen button

A floating keycap with a chestplate glyph, drawn the way Better F3 does it.
Tapping it toggles the module — grey while off, green while on — so switching
Auto Armor off mid-game no longer means leaving the world and opening the mod
menu. It can be moved in the HUD Editor or hidden with the new **Show Screen
Button** setting (on by default).

---

## Fixed in 1.0.1

- **Clean Up worked on a hopper but never on a chest.** The equip path's
  manager-class check sat in front of the Clean Up branch, and it only admits
  the crafting manager and the base class. A hopper happens to use the base
  class; a chest has its own subclass and was turned away every time. The check
  now guards the equip path alone, and a storage screen is recognised by the UI
  collections it actually carries.
- **Armor the player never wore was ignored.** Only the piece displaced by an
  upgrade was ever handed back; looted armor stayed in the inventory. The scope
  test relied on a registry Chest Stealer writes, but the two packs are separate
  libraries with a copy each, so Auto Armor was reading one that is always
  empty. It now records what you were carrying when the screen opened and treats
  anything beyond that as loot — which also covers armor you picked up by hand.
  Identical copies are counted, so walking in with two diamond chestplates and
  looting a third puts only the third in scope.
- **A piece could be passed back and forth.** Armor handed back counts as yours
  again straight away, so Chest Stealer taking it out once more does not start a
  loop between the two modules.
- **An empty inventory lost its first piece.** The game answers "this slot is
  empty" and "there is no such slot" with the same object, so a player who
  opened a chest carrying nothing had their first looted piece recorded as their
  own. The container grid now settles that ambiguity.
- **Free container slots are proven before use.** The same ambiguity meant a
  piece could be aimed at a slot that does not exist. A slot is now used only
  once it is proven to be inside the grid; anything unproven counts as a full
  container and the piece stays with you.
- **Settings that are toggles stay toggles.** A launcher control type that only
  ever reports `true` is no longer picked for a stored on/off setting, so a
  switched-off option cannot come back on by itself.

---

## Discord post

```text
Auto Armor 1.0.2

• NEW — Drop Delay
  Control how fast armor is dropped on the ground: 0–2000 ms, 0 by default.
  Independent of Equip Delay, and 0 keeps the speed you already have.

• Drop Armor On Ground
  A switch of its own, next to Clean Up Armor — not a mode inside it. Turn it
  on alone and open your inventory: Auto Armor equips the strongest armor
  first, then drops every piece weaker than or equal to what you are wearing
  as a real item, exactly like dragging it out yourself. A better piece you
  cannot equip and anything on your cursor are held back. Off by default,
  and Clean Up works with it off.

• Clean Up Armor
  Leftover armor goes back into the open chest, so a raid ends with the best
  set worn and a clean inventory. Off by default. Disposal Scope (This Chest
  Only / Any Weaker) and Keep Enchanted Armor come with it.

• On-screen button
  A floating keycap toggles the module from the HUD: grey off, green on.
  Move it in the HUD Editor or hide it with Show Screen Button.
```
