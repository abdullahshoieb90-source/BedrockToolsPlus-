# Auto Armor 1.0.1 — release notes

`AutoArmor.levipack`, entry `libAutoArmor.so`, Minecraft Bedrock 1.26.60.x.
Everything below is new since 1.0.0. Settings carry over; the two new ones are
off by default, so an existing install behaves exactly as before until they are
switched on.

---

## New

### Clean Up Armor

The chest-raid companion. With a storage screen open, every armor piece that is
clearly beaten by what you already wear is put **back into that open
container** — a chest run now ends with the best set worn and nothing left
filling the inventory. The piece an upgrade just took off goes the same way.

Off by default. Three settings come with it:

| Setting | Default | What it does |
|---|---|---|
| **Clean Up Armor** | off | The rule itself |
| **Disposal Scope** | `This Chest Only` | `This Chest Only` touches only armor that arrived during this visit; `Any Weaker` considers the whole inventory |
| **Keep Enchanted Armor** | on | Mending, Thorns and Protection III and above are kept whatever they score |

It hands items away, so every doubt resolves towards keeping them: nothing runs
without a storage screen in front of you, the worn piece has to win by a real
margin rather than a hair's breadth, an unreadable worn set stops the rule
outright, a container with no free slot keeps the piece, and nothing is ever
dropped on the ground.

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
  With a chest open, armor that clearly loses to what you wear goes back
  into that chest, so a raid ends with the best set worn and a clean
  inventory. Off by default. Disposal Scope (This Chest Only / Any Weaker)
  and Keep Enchanted Armor come with it. Nothing is ever dropped on the
  ground, and a near-tie is kept as a spare.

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
