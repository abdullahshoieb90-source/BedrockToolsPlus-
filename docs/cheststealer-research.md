# ChestStealer — Android 1.26.60.X

## Requested behavior

Automatically transfer items when a chest is opened, in singleplayer and on
servers. Stop when inventory has no room. Do not risk lost items or crash the
world. No ChestStealer module is registered, no hook or transfer is enabled,
and there is no installable package yet.

## Existing code assessed

- `src/modules/visual/itemhighlighter.cpp` intercepts
  `ContainerScreenControllerHandleAutoPlace` for selection tracking. Its
  declared native signature is `void(void*, int, const std::string&, int)`.
  That is evidence of a potential UI action path, not evidence that it is safe
  to call for an arbitrary chest, that the signature is correct at every call
  site, or that the server accepted the move.
- `src/modules/misc/autoarmor.cpp` accesses the container manager on a UI tick
  and uses selected transfer methods for armor in its supported layouts. It has
  explicit checks to avoid dereferencing nonexistent UI collections. This is
  not proof of chest collection names, slot bounds, chest type identification,
  request identity, or server acknowledgement. The user reported a separate
  AutoArmor synchronization problem; do not assume all transfers are synced.
- `src/modules/misc/cheststealer_policy.hpp` and its host tests implement a
  conservative one-request-at-a-time policy. They are not connected to the
  game. An adapter must establish fresh screen/session identity, chest type,
  item/slot and destination capacity, UI-thread ownership, the supported build,
  and an authoritative response for each individual request. On unknown
  evidence, timeout, manual input or screen change, the policy stops. Do not
  equate a local optimistic change or a native return value with server success.

## Host-side selection component

`src/modules/misc/cheststealer_selection.hpp` selects a source only if a complete
stack fits in the verified destination snapshot, including compatible partial
stacks; it can skip a larger stack to select a smaller one. Unknown or malformed
slots, unknown source takeability and inconsistent stack limits fail closed;
positively blocked stacks are skipped. Its tests cover full inventory, locked or
unknown source items, partial stacks, unstackable items, invalid evidence and
5,000 randomized layouts.
This is a conservative host-only component: it intentionally does not take a
partial stack, and `NoCompleteStackFits` does not necessarily mean the inventory
is literally full. There is no Android source for its inputs yet. Integrating it
requires proving exact native stack compatibility (including components), slot
acceptance and auto-place destination order, a consistent snapshot and a fresh
revalidation; using item IDs alone as compatibility keys would be unsafe.

`src/modules/misc/cheststealer_controller.hpp` connects the host policy,
selector and multi-request correlation to an abstract platform contract, without
installing hooks or registering anything. A submission must prove capture of all
its native request IDs; the controller waits for every response and calls the
platform for authoritative full-transfer verification before proceeding. It stops
on unsafe context, failed submission, rejection, uncertain capture or timeout.
Tests use a fake platform and include stale responses, multi-response operations,
full inventory, user input and session changes. There is **no** production
implementation of this platform; fake responses do not prove Android/server
behavior. Calls must be serialized on the verified UI thread. The platform must
revalidate before submission and prove response provenance and ID non-reuse.
The controller also refuses an open using a previously consumed or older
session generation, including after a failed observation of the slots. The
adapter still must allocate nonzero, strictly increasing generations across
controller recreation and connection/world changes; counter wrap must disable
the operation. This host guard alone cannot verify a real open event.

`cheststealer_verification.hpp` provides an optional, conservative comparison
of two copied frames: it accepts only an emptied source and exactly the same
number of identical items gained in the destination, with no unrelated slot
changes. Rearrangements and partial moves fail. This comparison cannot establish
that frames are server-authoritative, that item identities match exactly across
frames, that all destinations are included, or that a competing operation did
not cause the changes. Those are independent adapter obligations; a merge key
valid only within a single snapshot is insufficient. It is not connected to an
Android adapter and does not turn local predictions into proof.

A historical `src/modules/player/cheststealer.cpp` exists at repository commit
`2ec366616bb1229770547cb189c6a0ae232f81d1` (PR #252), but depended on missing
headers and was excluded from the build. Its fallback infers a container size
from the highest occupied slot and its success check compares client-side slot
counts; neither establishes bounds nor server acceptance. Do not restore that
implementation as a verified adapter or adopt its claim that desync is impossible.

## UI data from the supplied resource archive

Read-only inspection of the Drive archive `vanilla part 1 كان موجود دخل ملف resources_pack part 1.zip` (SHA-256 `1436b5ae3738a41e8072e43c1fdfe181088b99b1d5442b34af7f1d29014e3963`) found `__brarchive/ui.brarchive` (SHA-256 `8d13e053654e3a832c7a99fe6f4ef53af1798ae474731036a127fef17638b1c5`). The archive has a version-1, uncompressed index, as described by the [brarchive format specification](https://github.com/bedrock-crustaceans/brarchive/blob/main/FORMAT.md). No archive content was executed or modified. The pack's exact match with the running game has **not** been established.

- `chest_screen.json` labels both chest grid collections `container_items`; the small grid is 9×3 and the large grid 9×6. Classic inventory uses `inventory_items` (27 cells) and `hotbar_items` (9 cells).
- Pocket's `pocket_containers.json` uses `container_items` for the container and `combined_hotbar_and_inventory_items` for the 36-cell player pane. It also defines single and double chest sizes 27 and 54.
- The chest UI definitions also use the same base layouts for ender chests, shulker boxes and barrels. Therefore `container_items`, grid size or a shared controller class by themselves **do not prove** that an ordinary chest is open. Resource packs can replace UI definitions; UI collection names likewise do not prove the manager map layout, source index mapping or native auto-place destination order. Item locks, protected slots, cursor, manual input and lifetime still need positive verification.

## Static analysis of the supplied Android ELF

Library SHA-256: `3c24bf3a20471be41449f1e5cd9354c657995468e412d1631d9828b3f3824892`. This is read-only static evidence for that file only, not permission to call the offsets below.

- The project's `ContainerScreenControllerHandleAutoPlace` pattern matched once within `.text`, at `0x09dd1fa0`; the FDE covers `[0x09dd1fa0, 0x09dd2448)`. The prologue preserves `x0`, `w1`, `x2`, and `w3`, consistent with the existing candidate signature. Its code builds a slot descriptor, gets a stack through manager vtable `+0x48`, finds a placement order and calls the manager's virtual slot `+0x80`; it then iterates destinations. It does not simply copy bytes into an inventory. The routine returns without an explicit success value for callers. This confirms a useful candidate for the original UI path, not safe calling context or a server acknowledgement.
- A direct branch scan found five references: `0x08978000`, `0x08a29d40`, `0x09dfb09c`, `0x09e00810`, `0x09e008e0`. The caller at `0x09e00810` passes `0x7fffffff` for the amount and forwards collection and index; `0x09e008e0` passes `1`. This supports the large-amount interpretation, but does not prove when it is safe to invoke or that indirect calls were found.
- The supplied RTTI dump identifies `ChestScreenController` primary vtable at `0x13779ec8`, slot 3 `0x09dd0400` (same tick routine used by the existing AutoArmor hook). `ChestContainerManagerController` primary vtable is at `0x137eba50`; its slot 16 (`+0x80`) resolves to `0x1012fea8`, shared with `ContainerManagerController`. That routine checks manager `+0x88` and has distinct simulation/non-simulation branches. The latter calls `0x1012eb64` and `0x1012eea0`; meanings and request/response behavior are not verified. Layout and vtable identity alone cannot establish an open, live chest or safe ownership.
- The independent [LeviLamina ContainerManagerController header](https://github.com/LiteLDev/LeviLamina/blob/main/src/common/common/mc/world/containers/managers/controllers/ContainerManagerController.h) names its corresponding method `handleAutoPlace(SlotData const&, int, vector<AutoPlaceItem> const&, vector<AutoPlaceResult>&)`. This supports the interpretation but is not proof of this Android ABI or behavior. Its [ItemStackResponseInfo header](https://github.com/LiteLDev/LeviLamina/blob/main/src/common/common/mc/network/packet/ItemStackResponseInfo.h) lists a result and client request ID, while [ItemStackNetManagerClient](https://github.com/LiteLDev/LeviLamina/blob/main/src/common/common/mc/world/inventory/network/ItemStackNetManagerClient.h) describes predictive state indexed by request ID and `handleItemStackResponse`. The supplied Android RTTI includes `ItemStackResponsePacket` and `ClientNetworkHandler`; we have **not** established the Android handler, packet layout, request ID extraction/correlation, or whether each use of the UI path issues a distinguishable request. Never treat the UI method's return or an optimistic local slot change as server acceptance.

### Response path traced further (static, exact ELF only)

The following narrows the missing response path but is **not** an Android hook
or a proof that a particular transfer generated a corresponding request:

1. RTTI identifies the primary `PacketHandlerDispatcherInstance<ItemStackResponsePacket, false>` vtable at `0x13b376d0`, whose slot 2 is `0x0cc55adc`. That 20-byte dispatcher loads `[x3]` into `x2` and branches through the receiver's vtable slot `+0x270` (index 78). The primary vtables for both `ClientNetworkHandler` and `LegacyClientNetworkHandler` resolve that slot to `0x0a2e1094` in this ELF. This is strong static evidence for the packet handler identity, conditional on the receiver being one of those types.
2. `0x0a2e1094` (FDE `[0x0a2e1094,0x0a2e1144)`) checks several context/packet conditions; after a player lookup it calls `0x0af5fdcc` (which reads `x0+0xa20`), passes `x19+0x30` in `x1`, and tail-branches to `0x10090954`. The non-nullness and ownership of that result are not proved, and one failure branch intentionally writes to address zero. Do not invoke it directly.
3. `0x10090954` (FDE `[0x10090954,0x1009193c)`) reads two pointers from `x1`, iterates with stride `0x30`, reads a byte at entry `+0x00` and a word at `+0x10`, and uses the word in a lookup before applying further logic. This agrees with the independent `ItemStackResponseInfo` shape and its result/request ID, but these observations do not prove safe parsing, packet lifetime, threading or that receiving a success implies every requested item was moved. In the reference [ItemStackNetResult](https://github.com/LiteLDev/LeviLamina/blob/main/src/common/common/mc/world/inventory/network/ItemStackNetResult.h), zero is success; it is still not a verified ABI contract for this Android build.
4. `ItemStackNetManagerClient` RTTI vtable slot 3 resolves to `0x1008e2c4`. It reads an optional object at `this+0x60`, reads a word at object `+0x08` when present, and constructs a two-word result at the ARM64 indirect-result pointer `x8`. This is consistent with the independent reference's `getRequestId()` returning a virtual `TypedClientNetId`, but it must not be called using a plain integer return signature. Whether the auto-place operation exposes a unique ID before the scope is ended, including batching/legacy paths, remains unproven.

### Important: a single auto-place may need multiple acknowledgements

The non-simulation branch of manager slot `+0x80` calls `0x1012eea0`. That
function loops through a destination vector and calls `0x1012d448` for each
entry at `0x1012f000`. The latter calls `0x101347fc` at `0x1012da20`, and
`0x108593c8` at `0x1012ddf0` on a normal path. When it reaches the network
manager and it is enabled, `0x101347fc` leads through `0x1008f2dc` to
`0x10859378`: if manager `+0x60` is null, that starts a request via
`0x1008f3bc`; the scope destructor `0x108593c8` calls `0x1008f57c` when
it owns that request. An existing outer request would change this behavior.

Therefore a single UI call can potentially create several request IDs, not just
one; static analysis does not establish exact counts or the wire send point.
The policy's one pending *UI operation* is not proof of one network request. A
future adapter must account for **all** IDs and verify the entire requested
move after all corresponding responses; first-success-wins is unsafe. The
current host platform has no mechanism for observing these IDs and remains
disabled. This also makes the selector's ability to combine several partial
stacks an especially important test case, not evidence of atomicity.
`cheststealer_correlation.hpp` supplies a host-only bounded aggregator for this
case: all captured IDs must receive acceptance and a separately verified final
transfer is still required. Its fake tests do not establish that the native
capture, packet identities, request-ID reuse prevention or final verification
are available on Android; the aggregator is not connected to the game.

### Container-open and close path (static, exact ELF only)

The independent [container-open protocol description](https://github.com/Sandertv/gophertunnel/blob/debef097bc858d88d6d429d7a5706a9c6bfce1d8/minecraft/protocol/packet/container_open.go) describes a window ID, a container type, a block position and an optional entity identity. Its [container type list](https://github.com/Sandertv/gophertunnel/blob/debef097bc858d88d6d429d7a5706a9c6bfce1d8/minecraft/protocol/container.go) names type zero generically `ContainerTypeContainer`, not ordinary chest. An ID can be reused; it is not a session generation. The [close packet](https://github.com/Sandertv/gophertunnel/blob/debef097bc858d88d6d429d7a5706a9c6bfce1d8/minecraft/protocol/packet/container_close.go) carries a window ID and type. These are independent protocol references and do not prove Android object layout or actual on-device ordering.

Additional inspection of the supplied ELF and RTTI dump found:

- `PacketHandlerDispatcherInstance<ContainerOpenPacket,false>` vtable `0x13b33e60` slot 2 is `0x0cc52f08`. It loads the packet pointer from `[x3]` and branches via handler vtable `+0x278` (slot 79). The corresponding close dispatcher vtable `0x13b33f80` slot 2 is `0x0cc52fd8`, which branches via `+0x280` (slot 80). For the RTTI-dumped `LegacyClientNetworkHandler` these slots are `0x0a303248` and `0x0a303500`; for `ClientNetworkHandler` they are `0x0a309e04` and `0x0a309e08`, both simple returns. This difference matters: selecting a hook solely by the base handler does not necessarily observe a real open.
- At `0x0c7658b8..0x0c765920`, one serialization branch reads packet bytes `+0x30` and `+0x31` with literal labels `Container ID` and `Container Type`; it passes `packet+0x34` to a helper, then reads `+0x40` with label `Actor Unique ID`. This is evidence for those fields on that branch, not a validated parser for every protocol/schema path. The close serialization branch at `0x0c761970..0x0c7619d0` reads `+0x2c` and `+0x2d` with those first two labels and a byte at `+0x2e`. The nearby serializer has an alternate branch, so neither layout is permission to blindly dereference packets.
- The legacy open handler copies data, constructs the RTTI-named `ContainerOpenPacket` lambda (its callable slot points to `0x0a321a14`) and passes it with `packet+0x34` to `0x0a2da2a8`. The callback checks its copied type byte and dispatches through a 38-entry jump table at `0x02d435a8`. Type zero reaches `0x0a321c70`; on a branch without an entity ID it checks a block-related object at the supplied position against several type constants. These checks can return without opening a UI. This supports investigating the callback as a type/lifecycle source, **not** assuming that receiving or returning from the open handler means a live ordinary-chest controller exists. Scheduling, packet-to-screen association, type constants and lifetime are not established.

No native hook or parser was installed. A verified adapter would need to correlate a successfully opened screen with the right connection, window, block and fresh monotonic generation, and invalidate it on all relevant close, disconnect and world-change paths. Packet type or ID by itself is insufficient.

### Packet batching and legacy requests

The independent gophertunnel implementation describes an
[`ItemStackResponse` packet](https://github.com/Sandertv/gophertunnel/blob/f53c54a73a253cb13bf3f5d6e78038a9b85ca140/minecraft/protocol/packet/item_stack_response.go)
as a list of response entries. Its
[`InventoryTransaction`](https://github.com/Sandertv/gophertunnel/blob/7a556a07335b663744b50d38062636ad8283f314/minecraft/protocol/packet/inventory_transaction.go)
comments also describe nonzero legacy request IDs that can receive an item-stack
response. These are independent protocol references, not proof of the supplied
ELF's wire path, packet memory layout or exact server behavior. A future adapter
must account for both supported request mechanisms or fail closed.

The host controller accepts a **complete response packet batch** after game
processing rather than immediately accepting the last entry. Thus a duplicated
or contradictory tracked ID appearing later in the same packet stops the
operation before verification. The 4096-entry bound is a defensive host limit,
not proof of the supplied game's behavior. The adapter still has to prove batch
completeness, packet lifetime, authenticity, request ownership, state freshness,
and protection against late responses and ID reuse across packets; the host
batch logic cannot establish those properties.

Before considering a hook, establish chain compatibility and callback lifetime,
thread ownership, client vs server/local-world behavior, and which request(s) are
created by each auto-place operation. An unsolicited packet or an unrelated
matching number cannot confirm a request. Runtime inspection has not been done.

## Experimental phone-only UI diagnostics

The opt-in `Chest Diagnostics` overlay (`src/modules/misc/chest_diagnostics.*`)
subscribes to existing screen-state and slot-selection events; it installs no
new native hooks and performs no transfers. It shows a bounded sequence for a
screenshot: O = generic container-open notification (published **before** the
original function), C = destructor notification before the original, S =
pre-selection event (which can be cancelled). It does not record coordinates,
item names, usernames, controller addresses or collection names. It cannot read
packet IDs or prove an item moved, a screen became ready, the container is an
ordinary chest, or the server accepted anything. Missing events are not evidence
of missing packets; the underlying hooks themselves may fail or be unavailable.

The module is excluded from the registry by default. A deliberately experimental
full build can opt in with xmake configuration `--chest_diagnostics=y`; it is
not included in the standalone module targets. The host fake-event and overlay
test exercises counting, bounded output and reset. **No Android build or device
test has been performed**, and no installable diagnostic package is provided.
A future phone test can share a cropped screenshot of the overlay, avoiding ADB
and file-storage permission assumptions. This does not replace the still-missing
request/response and authoritative-state diagnostics.

## Outstanding before release

1. Verify chest screen and collection identifiers, slot counts and lifecycle,
   including single/double chests and both UI layouts, on this exact build.
2. Trace the legitimate UI move path and confirm its C++ ABI, thread, ownership,
   restrictions, capacity behavior and interoperability with existing hooks.
3. Establish how to correlate an authoritative server response or rejection to
   the exact request; do not assume local changes or a timeout mean success.
4. Test full inventories, partial stacks, simultaneous manual interaction,
   server latency/rejection, disconnect/reopen and competing mods. Stop when
   evidence or identity is uncertain; do not drop items or mutate raw slots.
5. Only register/package after the adapter and Android/device behavior are
   verified. Colab may help with read-only static analysis of the supplied ELF;
   it cannot prove server synchronization or on-device behavior by itself.
