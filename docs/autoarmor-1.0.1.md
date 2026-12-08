# Auto Armor 1.0.1 — release notes

`AutoArmor.levipack`, entry `libAutoArmor.so`, Minecraft Bedrock 1.26.60.x.
Everything below is new since 1.0.0. Settings carry over: an existing config is
read exactly as it was, and a config written before **Disposal Target** existed
stays on `Open Container`, so nothing a player already owns starts being dropped
on an upgrade.

---

## New

### Clean Up Armor

The chest-raid companion. With a storage screen open, every armor piece that is
clearly beaten by what you already wear is put **back into that open
container** — a chest run now ends with the best set worn and nothing left
filling the inventory. The piece an upgrade just took off goes the same way.
**Disposal Target** can send those pieces to the ground instead; see
[Drop On Ground](#drop-on-ground) below.

Off by default. Four settings come with it:

| Setting | Default | What it does |
|---|---|---|
| **Clean Up Armor** | off | The rule itself |
| **Disposal Scope** | `This Chest Only` | `This Chest Only` touches only armor that arrived during this visit; `Any Weaker` considers the whole inventory |
| **Keep Enchanted Armor** | on | Mending, Thorns and Protection III and above are kept whatever they score |
| **Disposal Target** | `Open Container` | Where a Clean Up piece goes: `Open Container` hands it to the open container, `Drop On Ground` throws it on the ground where you are standing |

### Drop Armor On Ground

A feature of its own, with its own switch — **not** a mode of Clean Up Armor.
Turn it on and clean up stays exactly the way you left it; turn Clean Up on and
nothing gets dropped unless you also asked for it. Neither implies the other, and
neither can switch the other on.

With **Drop Armor On Ground** on, open your **own inventory screen** and every
armor piece that is not currently worn leaves the inventory as a real world item —
the same `ItemStackRequest` the game builds when you drag a piece out of the
inventory window, so the server validates it exactly as it validates your own
drop. Nothing is written into slot memory and no item is deleted.

It takes **every piece that is not worn**, weakest first — including a spare as
good as or better than what you wear. The container rule's "clear loss" margin,
its session scope and its enchantment guards exist to protect armor you chose to
keep, and that is not what an explicit drop means, so they do not apply here. Two
things are still held back: a piece that would be *worn* (the best item for an
empty armor slot) is left for the equip path, and nothing is dropped while
something sits on the cursor.

**Off by default**, and it stays off on any config that predates it, so installing
an update never starts throwing armor away. Clean Up's **Disposal Target** relates
to the container rule only; it has no say over this toggle, and `Open Container`
remains its default.

It hands items away, so every doubt resolves towards keeping them: nothing runs
without a screen open in front of you, the worn piece has to win by a real margin
rather than a hair's breadth, an unreadable worn set stops the rule outright, and
a container with no free slot keeps the piece.

The drop is the one call in this module that no signature covers, so it is
guarded by a layout check: `ContainerManagerController::handleDrop` is vtable
slot 23, and it is only called when the manager's table still matches the four
implementations those slot numbers were derived from. If the game's table moved,
the piece stays in the inventory.

Slot 23 and the payload layout were checked against the LeviLamina header, which
is generated from the shipped library, and `scripts/verify_handle_drop.py` checks
them again against a concrete `libminecraftpe.so`: the vtable is found through its
RTTI, every slot is printed with the symbol that fills it, and the anchors land
where the table says. One thing that check settled: the game takes
`ItemTransferAmount` **by value**, not by reference — the mangled name is
`...ERK8SlotData18ItemTransferAmount`, not `...RK18ItemTransferAmount`. The
module builds the same 12 bytes either way; what differs is how the platform ABI
hands them over.

### On-screen button

A floating keycap with a chestplate glyph, drawn the way Better F3 does it.
Tapping it toggles the module — grey while off, green while on — so switching
Auto Armor off mid-game no longer means leaving the world and opening the mod
menu. It can be moved in the HUD Editor or hidden with the new **Show Screen
Button** setting (on by default).

---

## Fixed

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
Auto Armor 1.0.1

• NEW — Clean Up Armor
  Leftover armor is disposed of so a raid ends with the best set worn and a
  clean inventory. Off by default. Disposal Scope (This Chest Only / Any
  Weaker), Keep Enchanted Armor and Disposal Target come with it.

• NEW — Drop Armor On Ground
  A switch of its own, next to Clean Up Armor — not a mode inside it. Turn it
  on alone and open your inventory: every armor piece you are not wearing goes
  on the ground as a real item, exactly like dragging it out yourself. Spares
  as good as your own included; a piece you would wear and anything on your
  cursor are held back. Off by default, and Clean Up works with it off.

• NEW — On-screen button
  A floating keycap toggles the module from the HUD: grey off, green on.
  Move it in the HUD Editor or hide it with Show Screen Button.

• Fixed — Clean Up now works on chests, not only hoppers
• Fixed — looted armor you never wore is handled, not just the piece an
  upgrade took off
• Fixed — armor is no longer passed back and forth with Chest Stealer
• Fixed — a full container keeps your piece instead of risking it
• Fixed all known bugs and improved stability
```
