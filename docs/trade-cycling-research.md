# Trade Cycling: Bedrock 1.26.60.X investigation

Status: **research / safety-policy prototype only**. No module is registered and
no game state is changed. In particular, the host tests do not demonstrate that
trade rerolling works in the game.

## Intended scope

Single-player only, manually request a new set of trades for the villager in the
current trade session, like the referenced Java Trade Cycling mod. Preserve
locked/traded villagers, never lose items in the trade inputs, and do not modify
remote servers. UI controls and actual Bedrock implementation remain open.

The original Java implementation handles the request on the server and checks
villager, trade XP and job site, then regenerates offers and sends an update.
This is a design reference, **not** a Bedrock ABI reference:
https://github.com/henkelmax/trade-cycling/blob/master/common/src/main/java/de/maxhenkel/tradecycling/TradeCyclingMod.java

## Observations

The provided ARM64 `libminecraftpe.so` has SHA-256
`3c24bf3a20471be41449f1e5cd9354c657995468e412d1631d9828b3f3824892`.
To reproduce the instruction ranges below with the user's library, install
Capstone (`python3 -m pip install capstone`), then run
`python3 scripts/analyze_tradecycling.py /path/to/libminecraftpe.so` (optional
`--range client-update`, etc.). The helper refuses any other library hash and
translates virtual addresses through ELF executable load segments. It only
reads the file; it does not test behavior on a device. Its ELF mapping tests
run with `python3 -m unittest discover -s tests -p 'test_*.py'`.

The previously extracted RTTI table contains these virtual tables (addresses
are library-relative virtual addresses for this one build, **not** callable
API or verified runtime signatures):

- `TradeableSystem`: `0x1384f1f0`.
- `Trade2ScreenController`: `0x13983020`; `TradeScreenController`: `0x139832c0`.
- `Trade2ContainerManagerModel`: `0x13d36218`.
- `MerchantRecipeList`: `0x13d6f870`.

The binary also contains EnTT type-name strings for
`EconomyTradeableComponent` and `LegacyTradeableComponent`, and save-data
strings `TradeExperience`, `TradeTier`, and `Offers`. These strings alone do
not prove offsets, save formats, or how to reset offers safely.

LeviLamina's current generated headers name `EconomyTradeableComponent` methods
`_generateTrades`, `getOffers`, and `createDataPacket`, and similarly describe
`LegacyTradeableComponent`. These headers are useful hypotheses, not guaranteed
layouts, offsets, or function addresses for the supplied Android binary:
https://github.com/LiteLDev/LeviLamina/blob/main/src/mc/entity/components_json_legacy/EconomyTradeableComponent.h

### Static follow-up: offer persistence (same SHA-256 only)

An ARM64 disassembly traced references to the `Offers` string. The following
are observations in this particular binary, **not offsets to call or write**:

- At `0x103a7bb8`, a small routine installs the address `0x13d6f880`
  (the `MerchantRecipeList` RTTI vtable address point plus 16 bytes), clears
  48 bytes after the vptr, and returns. This is consistent with construction of
  an empty recipe list; it does not generate offers.
- Code beginning at `0xc4a91f0` accesses `Offers`, fetches a list pointer from
  its object's `+0x20`, and calls its virtual slot at byte offset `0x38`.
  This is consistent with serializing the existing list, not a reroll.
- The code around `0xc4a97f4` tests for `Offers`, allocates `0x38` bytes if
  the object at `+0x20` is absent, calls the routine at `0x103a7bb8`, and
  invokes virtual slot `0x30` using the retrieved data. This is consistent
  with loading offers. Neither the containing type nor the full ABI is proven.
- Code at `0xc4ad394` copies the contents of another list into the object at
  `+0x20`, allocating a list first if needed. Another routine at `0xc4adb48`
  iterates recipes (stride `0x1b0`) and calls several per-recipe routines.
  Their semantic identities, side effects, and thread ownership are not proven.

### Static follow-up: generation and packet candidates

Further tracing on the same build found two stronger candidates, but neither
has been validated in a running game:

- `0xc4ab3ac` appears to be the economy component's generation routine. It
  retrieves a trade table through `0xc4a8d3c`, allocates a new recipe list,
  replaces and destroys the prior list, builds recipes, and records a path.
  The object layout and the two string members at `+0x40` and `+0x80` are
  consistent with the same-version LeviLamina header's trade-table path and
  generated-table path. When an existing list and the paths match, this
  routine returns without generating another list. Therefore calling it again
  is **not** by itself a reroll. Its old-list destruction, early exits, and
  interactions with tier/XP all need further investigation before mutation.
- `0xc4aa694` appears to fetch the offers and may invoke the routine above.
  It has a separate conversion/transfer path involving an old list. Its behavior
  is not evidence that resetting offers is safe for a previously traded villager.
- `0xc4ad728` calls the offers accessor and serializes the list with virtual
  slot `0x38`, using a hidden return pointer in `x8`. It is a candidate for
  `createDataPacket`, not a confirmed callable signature. A component-dispatch
  routine at `0xfdb2b50` tail-calls it. ServerPlayer vtable slot 193 points to
  `0xf4a6870`; its behavior and same-version `ServerPlayer.h` are consistent
  with `openTrading`. This increments a container ID, creates a packet through
  the dispatcher, sends it through slot 229 and constructs a new container
  manager. Calling the whole function is therefore not an in-place refresh.
- The update packet dispatcher at `0xcc53d2c` invokes client-handler vtable slot
  114. In both ClientNetworkHandler and LegacyClientNetworkHandler, that slot
  points to `0xa2f07b4`. It looks up the merchant ID, invokes `0xfdb2800`
  (consistent with `Actor::setOffersFromPacket`), then calls LocalPlayer slot
  193 (`0xaf61cfc`, consistent with `openTrading`). The latter first calls
  `0x101fbab8`, which returns false if `Player +0x578` is non-null. This is a
  plausible way to update the client component without reopening an active
  screen, but the actual screen refresh, selection state and packet lifetime
  still need runtime verification. Sending a packet by guess is not enabled.
- `0x101f6790` stores the incoming manager shared pointer at Player `+0x578`
  and its control block at `+0x580`, consistent with
  `Player::setContainerManagerModel`. The Trade2 manager constructor at
  `0x10166eb0` stores its entity ID argument at manager `+0x140`; vtable slot 2
  reads the container ID at `+0x50`. Several Trade2 manager code paths retrieve
  the actor by that entity ID and call `0xfdb1d18` (consistent with
  `Actor::getTradeOffers`). These are promising identity/refresh evidence, but
  do not establish object lifetime, exact item-slot semantics, a non-reused
  session epoch, or permission to use the offsets on another build.
- Same-version generated headers describe `UpdateTradePacketPayload` with an
  entity unique ID and a container ID. This is a cross-check, not proof of its
  Android in-memory layout or of safe ownership during asynchronous delivery.
- The actor save-data code near `0xfd8b0bc` associates `TradeTier` with actor
  data ID `0x65`, and the code near `0xfd8b178` associates `TradeExperience`
  with `0x67`. This matches the generated `ActorDataIDs.h` (`0x66` is
  `MaxTradeTier`, **not** experience). The matching `MerchantRecipe.h` and
  simple getters around `0x103a7768` suggest recipe uses at `+0x184` and max
  uses at `+0x188`, with a `0x1b0` Android stride. However the code at
  `0xc4adb48` resets uses, so a zero uses count alone cannot prove a villager
  has never been traded with. XP alone may also be insufficient for custom
  content awarding zero XP. The authoritative never-traded criterion and
  absent/malformed data behavior must be established before permitting a roll.

The missing pieces are authoritative lookup and session identity, a safe way to
force a fresh roll, and the update path for an already-open trade. These static
observations are insufficient to implement them. In particular, zeroing a
pointer or changing the generated path could cause ownership errors, lost offers,
desynchronization, crashes, or world corruption. No such calls are enabled by
this prototype.

### Colab Ghidra follow-up

The user's headless report produced 14 decompilations for the same library hash.
Only the raw executable text was imported, with no data, relocations or automatic
analysis, so a `SUCCESS` means Ghidra returned pseudocode, **not** that it
recovered exact function boundaries, signatures or semantics. The log reports
pcode/disassembly warnings, and some output follows paths beyond plausible
function ends. Verify every critical inference against ARM64 instructions.

Useful corroboration and refinements from the report:

- The `0xc4ab3ac` candidate accesses the two string-like fields and, on a
  generation branch, allocates a `0x38`-byte list, replaces `+0x20`, destroys
  the previous list, uses actor data ID `0x65`, builds entries, and copies the
  current path into `+0x80`. Crucially, if a previous list exists and its
  recorded generated path is **empty**, it also copies the current path and
  returns without generating. Merely clearing the generated path therefore
  does not reliably reroll. Other branches and side effects remain unverified.
- The `0xc4aa694` candidate shows a separate branch for byte `+0x98` with an
  existing list: it detaches that list, calls three helpers
  (`0xc4aa760`, `0xc4aac08`, `0xc4ab1ec`), destroys the old list and clears
  the flag. This is consistent with the header's conversion/transfer concepts;
  it is not a verified safe reroll API and must not be triggered by writing
  the flag.
- The `0xc4adb48` candidate iterates the existing recipes and invokes routines
  consistent with demand adjustment and setting a use counter to zero. That is
  consistent with *restocking*, not randomly choosing new recipes, and would
  defeat a check based solely on current recipe use counts.
- The client update handler applies packet data to the actor and then requests
  `openTrading` on the local player; the server open candidate both sends a
  packet and constructs a container manager. Neither output proves that an
  already-open trade UI will refresh, or that its slots remain safe.

The generated output's apparent argument lists (including a misleading return
for the packet builder) are not reliable Android calling conventions. Further
work still requires establishing authoritative session and never-traded checks,
actual regeneration ownership, and a tested refresh/persistence path.

### Second Colab report and independent ARM64 cross-check

The second report contains nine further pseudocode results; the log reports
missing-code pcode warnings for several of them, and Ghidra explicitly warns
about bad control flow and type propagation. `SUCCESS` does not resolve this.
The following were cross-checked against actual instructions on the same SHA:

- `0xc4aa760` starts with two arguments in `x0`/`x1`, not the misleading
  Ghidra prototype. With a non-null old list it calls `0xc4ab3ac`, immediately
  dereferences the resulting list at component `+0x20`, and works through new
  and old recipes. A failed generation can therefore be unsafe on that path;
  do not imitate it by detaching a list or setting the conversion flag.
- `0xc4ab1ec` reads actor-data ID `0x67` and later works with tier and XP
  requirements. In context it is a likely XP/tier reconciliation step, not an
  independently proven reroll. Its output may affect progression.
- Direct calls to `0xc4ab3ac` also occur at `0xc57168c` and `0xc57171c`.
  Both first test whether the component's offer list is null; afterward the
  caller iterates existing recipes and invokes per-recipe routines, then calls
  the XP/tier helper and player virtual slot `0x608`. This is a candidate
  trade-effect update, **not** evidence of a supported reset of non-null offers.
  Do not infer a callable signature for this callback.
- `0xf4a7bb0` installs a manager through `0x101f6790` after handling its shared
  ownership. This reinforces that reopening is not a simple refresh. Packet
  sequencing, item return and screen state remain unverified.
- Trade2 manager vtable slot 22 (`0x10168224`) looks up the actor using manager
  `+0x140` and performs multiple checks, including a comparison involving the
  saved value at `+0x150`. The generated header describes an `isValid(float)`
  override, which is consistent with the floating-point argument and these
  checks, but its identity and exact behavior remain unverified. Even a valid
  manager does not establish single-player, empty input slots, or that a
  merchant was never traded; it cannot replace the fail-closed policy.
- The generated Trade2 screen header describes cached recipe and per-tier data.
  Together with the client-open gate, that is a reason not to assume replacing
  the actor's list will refresh the already-open UI; the actual invalidation
  mechanism and selected-recipe lifetime remain unresolved.

For reproducible direct-branch candidates, run
`python3 scripts/find_tradecycling_branches.py /path/to/libminecraftpe.so 0xc4ab3ac 0xc4aa694`.
The tool scans the text range only, distinguishes B from BL and refuses a
wrong SHA. It cannot detect indirect calls or distinguish embedded data and
dead code from reachable instructions; matches must be checked independently.
Additional disassembly ranges are in `scripts/analyze_tradecycling.py`.

### Unwind boundaries and earlier pseudocode limitations

Using the verified library's GNU unwind table gives these FDE ranges (half-open):

| Candidate | Unwind range |
| --- | --- |
| old-offer helper 1 | `0xc4aa760..0xc4aac08` |
| old-offer helper 2 | `0xc4aac08..0xc4ab1ec` |
| XP/tier helper | `0xc4ab1ec..0xc4ab3ac` |
| generation candidate | `0xc4ab3ac..0xc4ad394` |
| server manager setup | `0xf4a7bb0..0xf4a7ef4` |
| manager validity candidate | `0x10168224..0x10168390` |

These entries are unwind ranges, not a guarantee of logical boundaries, ABI or
safe usage. They show why the previous raw-text pseudocode must be treated with
extra caution: Ghidra's unbounded disassembly followed paths into subsequent
functions, so pseudocode attributed to helper 1 also included code from helpers
2 and 3. Assembly cross-checks above are confined to relevant entry sequences;
complex pseudocode, inferred parameters and behavior beyond these ranges are not
reliable. `scripts/find_tradecycling_functions.py` reproduces these ranges using
only the matching hash and validates each index entry against its FDE; tests use
synthetic data. `tools/tradecycling_ghidra_bounded.py` is a new headless script
that requests restricted disassembly and function bodies for supplied FDE ranges.
It was run in Ghidra on the raw text, but its apparent restrictions did **not**
reliably constrain the decompiler's output. See the audit below. Even truly
bounded decompilation would not establish runtime semantics.

### Bounded Colab report: contamination still present

The report `tradecycling_bounded_20261201_120031.zip` reported nine `SUCCESS`
results and the log reports three missing-code pcode warnings. `SUCCESS` is only
an indication that pseudocode was produced. `scripts/audit_tradecycling_report.py`
checks declarations and flags warnings, unknown registers, and control-flow
labels outside declared ranges; it does not establish correctness or detect every
kind of contamination. On this report it flagged both old-offer helpers,
generation, client apply and server-manager output for out-of-range labels;
the latter two also have numerous warnings or unknown registers.

This is not merely a cosmetic label issue. In `generation`, the output after
`LAB_0c4ad390` pretends the call at `0xc4ad390` returns and proceeds into code
with a label at `0x9aa0108`. ARM64 shows `0xc4ad390` is a call to
`0x135e0510`, and `0x9aa0108` belongs to the different FDE
`[0x9a9fffc,0x9aa012c)`. Thus the latter code must **not** be attributed to the
generation function. Similarly, helper 1's pseudocode contains labels in the
other two helper FDEs. The raw text lacks data and nonreturn metadata; even an
in-range label count of zero does not prove the pseudocode correct. Use assembly
and independent evidence, not the generated prototypes or fabricated tails.

The bounded generation report still shows the earlier list/path checks, including
an existing list with empty recorded path taking the copy-and-return path. The
`manager_valid` report has no emitted warnings or out-of-range labels and its
key checks were cross-checked in ARM64: the code uses manager `+0x140` in a
virtual lookup, compares `+0x150` with a value returned by `0xfd8c4b8`, and has
other conditional checks. The names, lifetime rules and security properties are
still unproven; this is not a single-player or never-traded test. Server open
constructs a new manager rather than demonstrating a safe in-place refresh.
No action should be taken from any pseudocode without independent validation.

### Definition copy and generation prerequisites: ARM64 follow-up

A further direct-instruction trace for the same SHA narrows what happens around
component initialization. These are code paths, not a validated way to reroll:

- `0xc4a8ad8` reads owner `+0x98`, looks for a definition, and copies two
  string-like fields into component `+0x28` and `+0x40`, plus other values into
  `+0x58..+0x7b`. An alternate route looks up a definition through a registry and
  copies from a different source layout. The generated header suggests `+0x40`
  is the trade table path; it is not independently proven that every profession
  change uses either route. The function contains no direct store to list
  pointer `+0x20` or generated-path field `+0x80`. This does not establish the
  side effects of called functions or component ownership.
- At `0xfd8b7a4` one path invokes this initializer, then invokes `0xc4a97b0`;
  the latter references the `Offers` save-data field and can load a recipe
  list. This order is consistent with initializing from a definition before
  reading saved data. Other caller paths and exact lifecycle conditions are not
  established, so this must not be treated as a method to change professions.
- The save/load trace links those fields to actual string keys in this binary:
  `0xc4a97f4..0xc4a9858` checks `Offers` and loads it through a virtual call;
  `0xc4a985c..0xc4a9878` tests the `ConvertedFromVillagerV1` key and can set
  byte `+0x98`; `0xc4a987c..0xc4a98b0` checks `TradeTablePath` and copies the
  retrieved value into `+0x80`. Conversely, the save-side candidate at
  `0xc4a9300` conditionally writes the conversion key and at `0xc4a933c` tests
  the `+0x80` string before constructing a `TradeTablePath` entry. The string
  literals were checked through ELF virtual-address mapping, not guessed from
  generated headers. This makes `+0x80` more plausibly a persisted generated
  path and `+0x98` a migration flag. It does **not** show that editing saved
  values, forcing migration, or touching an active offer list is safe.
- In the generation candidate, when the current path at `+0x40` is nonempty and
  a list already exists, the code returns without replacing it if the previous
  path at `+0x80` is empty or matches. It takes the generation branch if the
  previous path is nonempty and differs. That branch first calls `0xc4a8d3c`;
  when lookup returns null it returns before the list replacement at
  `0xc4ab4b8..0xc4ab4cc`. The lookup checks additional owner/world state and
  can try a `.json`-stripped path after a failed first lookup. A successful
  static branch is **not** evidence that changing either path manually is safe:
  the branch destroys the old list and may change trade progression, and we
  have not established the component, side, thread, ownership or screen state.

The added named ranges `component-definition-copy`,
`component-explicit-definition-copy`, `trade-table-lookup`, and
`actor-init-and-load`, `trade-component-save` and `trade-component-load` in
`scripts/analyze_tradecycling.py` reproduce this trace. Add `--verify-save-keys`
to check the three exact NUL-terminated literals through ELF load segments.
They remain read-only and require the matching library hash. The observation is
specific to this binary and says nothing definitive about behavior packs or
whether a particular villager has ever been traded with.

### Trade2 screen snapshot and slot dispatch: ARM64 follow-up

For the same library hash, a bounded instruction-level trace adds the following
specific observations, still without establishing a working refresh protocol:

- At `0xa6516e4`, code in the Trade2 screen constructor calls the wrapper at
  `0x10153a7c` and transfers its returned three-pointer vector into screen
  fields `+0xea0..+0xeb0` at `0xa65170c..0xa651710`. The wrapper calls
  `0x10153b54`; that routine looks up the actor with the manager's `+0x140`,
  calls `0xfdb1d18`, iterates entries at stride `0x1b0`, calls `0x103a7778`
  for each, and builds a vector of integer counts. This is consistent with the
  generated `Trade2ScreenController.h` field `mNumberOfTradesByTier`. The header
  is a hypothesis, not proof of Android C++ ABI. At minimum the constructor
  initializes a copy; do not assume replacing an actor's offers automatically
  refreshes this screen-owned vector. This trace does not exclude another
  update or invalidation path elsewhere.
- Trade2 screen vtable slot 16 (`0xa653840`) calls virtual byte slot `0xe0`
  on its `+0xe90` object, then tail-branches to `0x9dd1158`, which dispatches
  byte slot `0xe0` on `+0xe80`. Those short code paths do not themselves rebuild
  the vector, but their virtual callees and other callbacks could have side
  effects; they have not been fully resolved.
- Trade2 manager vtable slot 10 (`0x10168004`) branches separately on indices
  0, 1 and 2 and obtains a referenced slot from three map entries via another
  virtual call; invalid indices use a fallback. The generated
  `Trade2ContainerManagerModel.h` describes those indices as `Item1`, `Item2`
  and `Sell`. It does not prove how to check authoritative occupancy, return
  items, or synchronize a concurrent client request. Never call or mutate
  those slots from guessed ABI/layout information.

Reproduce these particular instruction sequences with `--range
trade2-screen-initial-counts --range trade2-controller-counts-wrapper --range
trade2-model-counts --range trade2-screen-tick --range base-screen-tick-tail
--range manager-get-slot` using `scripts/analyze_tradecycling.py`. An external
header reference is https://github.com/LiteLDev/LeviLamina/blob/main/src-client/mc/client/gui/screens/controllers/Trade2ScreenController.h
and the model header is https://github.com/LiteLDev/LeviLamina/blob/main/src/mc/world/containers/managers/models/Trade2ContainerManagerModel.h.
No generated game library or proprietary report is included in this repository.

The user has declined an experiment involving a risk of crash or world
corruption, even in a temporary world. Do not ship or ask them to run an unsafe
mutation prototype. Before integrating a mutation adapter, substantially more
proof of safety is needed. Any eventual device validation would require the
user's agreement and a backed-up world on the matching build, without other
players, including the full sequence: open a fresh villager trade, change offers through a proven
server-owned mechanism, verify the displayed counts, selection, prices and
items correspond to the server, close and reopen the screen, then save and
reload the world. Repeat with occupied inputs, a traded villager, changed or
closed sessions, despawn, world changes, and attempted multiplayer; the feature
must refuse any case whose safety cannot be established. Record whether normal
container closing returns each item; do not assume it does. No current module
implements this experiment, and the static trace alone cannot verify it.

The official trade-table documentation explicitly permits configuring
`trader_exp` on a trade, strengthening the need to treat zero XP as insufficient
proof of never having traded for arbitrary custom content:
https://learn.microsoft.com/en-us/minecraft/creator/documents/createtradetable
The current Bedrock samples show job changes add/remove component groups and
`minecraft:resupply_trades` adds a resupply component; they do not prove that
forcing these events during an open trade is safe:
https://github.com/Mojang/bedrock-samples/blob/46d817108cc218bfb4f6e8b93debf4d438eacadb/behavior_pack/entities/villager_v2.json
These samples are not evidence of the exact definitions in the user's world.

## Comparing saved villagers (experimental, no game modification)

`scripts/inspect_trade_world.py` takes an exported `.mcworld`/ZIP archive, never
an open world directory. It extracts the archive's `db` files into a temporary
folder and opens **only that copy** with `amulet-leveldb` and `amulet-nbt`.
LevelDB itself can write to the temporary copy; the source archive is not
opened for writing. The script inspects modern `actorprefix` records and reports
villager storage keys, `UniqueID`, selected saved trade fields and recipe
counters when present. It does not read old chunk-embedded actor records and
cannot promise every world version or data layout is supported. Failed records
are counted, not interpreted as proof of absence. Missing values are unknown,
not zero. Storage keys and IDs are not guaranteed stable or globally unique.

To gather preliminary runtime evidence, use a **new disposable single-player
world**, no add-ons, and one identifiable villager with a workstation:

1. Open the villager's trade without completing a trade; close it, save and
   exit the world, then export a copy (`before.mcworld`).
2. Reopen the same world and complete exactly one trade with that same villager.
   Close the screen, save and exit; export again (`after.mcworld`).
3. Keep a separate backup and do not edit either export. If the user agrees to
   share the two exports, inspect the corresponding saved fields, considering
   missing data and identity ambiguity. More controls and tests are required;
   two snapshots cannot establish a universal never-traded predicate, game-thread
   safety, or UI refresh.

The exported world can contain usernames, locations, builds and inventory data;
use a new throwaway world and share it only if comfortable. The inspector does
not upload anything. Its JSON output still contains entity IDs and trade-table
paths, so treat it as potentially sensitive. Install `amulet-leveldb==1.0.7`
and `amulet-nbt==2.1.8` with `pip` in an isolated environment with compatible
native build tools, then run `python3 scripts/inspect_trade_world.py
before.mcworld` and again with `after.mcworld`. Dependencies are optional and
are not included in this repository. The end-to-end test uses synthetic LevelDB
records; real-world compatibility is not assumed for all versions or formats.

### First real-world snapshot comparison

Two user-supplied exports of one test world were examined using temporary
copies. Each contained one `minecraft:villager_v2` record with the same
storage key and `UniqueID`, suggesting the same leatherworker in this limited
comparison. Both snapshots yielded zero unreadable `actorprefix` records.
Observed saved values:

| Field | Before | After |
| --- | ---: | ---: |
| `TradeExperience` | 0 | 3 |
| `TradeTier` | 0 | 0 |
| `Riches` | 0 | 21 |
| Recipe count | 9 | 9 |
| One recipe's `uses` / `traderExp` | 0 / 1 | 3 / 1 |

All other listed recipe uses were zero in both snapshots. The user confirmed
performing the trade three times, consistent with the observed increase in
`uses` and XP for this particular offer. Recipe data also changed in other
details, and a use count alone does not prove a number of separate clicks in
other circumstances. The saved `definitions` list had the same members in a
different order; it is not evidence of a lock bit.
This comparison is evidence for these saves only, not a general rule:
restocking can reset uses, custom offers can award zero trader XP, `Riches`
has not been established as a never-traded predicate, and IDs can be reused.

Both `level.dat` files report `lastOpenedWithVersion` `[1,26,66,1,0]` and
`MinimumCompatibleClientVersion` `[1,26,60,0,0]`. The user confirmed that the
provided library came from the same installed game version. This confirmation
is useful context, but does not itself independently verify that the running
library bytes have the SHA used in the earlier static analysis. They also have
`MultiplayerGame` and `LANBroadcast` set to 1. These are saved settings, not
proof that another player connected, but they are **not** single-player-only
proof; the eventual adapter must not infer safety merely from local hosting.
The sample contains no evidence for the actual authoritative thread, active UI
or whether in-flight inventory operations were drained. No world files or
player-identifying data are included in the repository.

### Trade notification candidate: uses, XP, and Riches

On the same SHA-256 library, the FDE `[0xc4a9f4c,0xc4aa4fc)` is a candidate
for `EconomyTradeableComponent::notifyTrade`, based on its recipe-list access,
argument flow, and same-version generated header. This is **not** a proven
Android signature, server-side call site or safe hook. Instruction-level trace:

- It rejects a negative recipe index, absent list or out-of-bounds index; it
  selects a `0x1b0`-stride recipe and calls `0x103a77a0` with the third
  argument. That helper adds the argument to recipe `+0x184`. The generated
  `MerchantRecipe.h` describes `mUses` there on this layout.
- In the path after a virtual gate, code reads actor-data IDs `0x65` and `0x66`
  and, only if the unsigned first value is below the second, gets ID `0x67`,
  adds recipe `+0x18c` multiplied by the third argument, and calls a helper
  that writes actor-data ID `0x67` when the entry/type is present. The header
  describes `+0x18c` as `mTraderExp`; IDs correspond to tier, max tier and
  XP in the generated definitions. Thus this candidate can increment uses
  without increasing XP, for example when the compare skips that update or the
  recipe's value is zero. This is a static path, not a gameplay guarantee.
- A later conditional call at `0xc4aa3d8` gates the addition of the byte at
  recipe `+0x22` multiplied by the third argument to component `+0x10`.
  The compared global's identity and full item semantics remain unverified.
  The constructor zeroes `+0x10`, and the save/load routines read/write it
  using the independently verified `Riches` literal at `0x24497fe`. The sample's
  0-to-21 change is consistent with three purchases costing seven emeralds,
  but a conditional increment is not a never-traded flag, nor proof that zero
  implies no trade. Neither the candidate nor this observation establishes
  safe capture of historical trades, especially before the mod was installed.
- Direct B/BL scan finds references at `0xfd9ac58`, `0x10157aa0`,
  `0x10159cb8` and `0x10829bf8`. These are static candidates only; reachability,
  client/server side, indirect callers, timing and thread are unresolved.

To reproduce, use `--range trade-notify-candidate --range
recipe-field-accessors --range trade-xp-setter-candidate --range
trade-component-save --range trade-component-load --verify-save-keys` with
`scripts/analyze_tradecycling.py`. These findings strengthen rejection of XP,
uses, or Riches alone as a universal never-traded predicate; they do not supply
an authoritative lock criterion or solve regeneration, safe ownership, session
lifetime, or UI synchronization.

Reference: https://github.com/LiteLDev/LeviLamina/blob/main/src/mc/world/item/trading/MerchantRecipe.h

### Regeneration ownership and dependent state

A further ARM64 trace of the same hashed library rules out treating the
candidate at `0xc4ab3ac` as a simple independent recipe generator:

- After a successful table lookup, `0xc4ab4b8..0xc4ab4cc` stores the new
  list at component `+0x20` and invokes virtual byte slot `+8` on the old
  list, if non-null. This happens **before** the tier and recipe construction
  loop finishes. The caller cannot assume the old list remains available if
  later processing fails. The exact virtual target and all exception paths
  have not been validated.
- At `0xc4ab544` and `0xc4ab550`, it calls helpers `0xc4aa5c4` and
  `0xc4a8e84`. Each follows the owner pointer at component `+0x18`, checks the
  data entry's presence and type, then can write the actor-data item payload
  and mark it dirty. The IDs are `0x65` (tier) and `0x66` (maximum tier),
  respectively. Therefore preparing an ostensibly temporary component with
  the real actor as its owner is **not** an isolated transaction; it could
  modify live progression before anyone swaps lists.
- Once the tier loop completes (`0xc4ab5d4` branches back to `0xc4ab56c`),
  the code calls `0x103a8c74` on the list before copying the path. That helper
  traverses `0x1b0`-stride entries and conditionally operates on each entry's
  `+0x1a8` field. The generated `MerchantRecipe.h` names a `RecipeNetId` at the
  corresponding location; it is plausible this is network-identity setup, but
  neither the helpers' meanings nor client/server uniqueness are verified.
  Replacing just a list without understanding those IDs and the client update
  risks stale selection or invalid transactions.

Reproduce using `--range generate-offers --range generation-tier-loop-entry
--range trade-tier-setter-candidate --range max-trade-tier-setter-candidate
--range recipe-net-id-helper-candidate`. These facts do not give a safe
rollback, mutation API or synchronization protocol, so no game code calls them.
Reference: https://github.com/LiteLDev/LeviLamina/blob/main/src/mc/world/item/trading/MerchantRecipe.h

### Profession-lock candidate (static investigation only)

The generated `DwellerComponent.h` names `_isLockedInToProfession`,
`trySetPreferredProfession`, and `hasPreferredProfession`. On the supplied
Android library, `PreferredProfession` is a verified NUL-terminated save key
used by nearby code. The FDE `[0xc4a7fe8,0xc4a81ec)` is a plausible candidate
for the named lock function: it looks up EnTT identifiers `0xed58c0e2` and
`0x9338d653`, which are the FNV-1a hashes of `EconomyTradeableComponent` and
`LegacyTradeableComponent` respectively. This is a correlation, not proof of
identity, object layout, thread, or callable ABI.

Instruction-level behavior of this candidate:

- When the economy-component lookup succeeds, it returns true if actor data
  ID `0x67` is present and nonzero or, otherwise, ID `0x65` is present and
  nonzero. Missing data falls through to a false return on this path.
- If that lookup fails, it tries the legacy identifier and, if present, calls
  `0xc3dd0c0`, which reads a 32-bit field at `+8`; it returns true only if
  this result is greater than zero. The generated legacy header labels its
  field at the corresponding position `mTradeTier`, but Android layout and
  function identity are not independently proven. If neither lookup succeeds,
  the candidate returns false.
- Nearby callers at `0xc4a7fb4` and `0xc4a8234` test its result, and one takes
  a branch before an operation on an object field at `+8`. These observations
  are consistent with profession gating but do not demonstrate that forcing a
  profession change or component event is safe.

Most importantly, **a false result is not proof that a villager has never
traded**. Missing components/data can also return false, and zero-XP custom
trades can leave both XP and tier zero even after trade. The proposed feature
must require separate, trustworthy evidence for both never-traded status and
profession unlock; when either is unknown it must refuse. No call to this
candidate or modification of any game state is integrated.

Reproduce the assembly with `--range profession-lock-candidate --range
profession-query-candidate --range profession-set-candidate --range
legacy-tier-getter-candidate --verify-save-keys` in
`scripts/analyze_tradecycling.py`. References:
https://github.com/LiteLDev/LeviLamina/blob/main/src/mc/entity/components_json_legacy/DwellerComponent.h
and https://github.com/LiteLDev/LeviLamina/blob/main/src/mc/entity/components_json_legacy/LegacyTradeableComponent.h.

## Safety prototype

`src/modules/misc/tradecycling_policy.hpp` is a standalone, unconnected pure
policy. It rejects unknown evidence, an unverified or unsupported loaded game
build, remote or non-single-player sessions, missing/changed worlds and
sessions, non-villagers, traded villagers, locked or
unknown professions, missing workstations, occupied trade slots, an occupied cursor, and inventory operations
that are pending or whose completion is unknown. `tradeSlotsEmpty` must cover
both inputs and output; cursor emptiness and settled transactions are separate
facts. A server-side empty-slot check alone cannot establish that the client has
no in-flight request. **There is currently no verified adapter to provide any of
these facts**. The policy captures IDs and world/session lifetime epochs, and
rechecks evidence at request consumption. The mailbox is mutex-protected, but
that does not protect game state, quiesce client/server transactions, or
invalidate an already consumed request. The eventual adapter must serialize evidence collection and
mutation on the authoritative world thread; it must also establish non-reused
epochs on world replacement and each trade open. A container ID alone can be
reused and is not a session epoch. Every piece of evidence must come from
verified Bedrock state; the policy cannot establish those facts itself.

Run `./scripts/run_tests.sh` or compile `tests/tradecycling_policy_test.cpp`
with `-std=c++20 -pthread -I src`.

### Integration constraints found in this repository

The existing `ServerPlayerNormalTick` RTTI-based signature is used independently
by Trajectory, Immersive Portals, and BetterF3. Their separate detours and the
hook backend's chaining/lifetime behavior have not been verified together for
Trade Cycling. Do not install another detour merely because the address
resolves; first establish safe coexistence and that the callback runs on the
correct authoritative thread for the current world.

Trajectory's `LocalWorldGate` tracks in-process server-player ticks for its own
preview. It does not prove the stronger condition required here: an integrated
server may host other players. In addition, a recent server tick alone does not
prove the trade session or inventory transactions are stable. Reusing this gate
as `singlePlayerSession` would violate the policy. The current local-player tick
and container-screen events are also not demonstrated to provide authoritative
merchant state or an atomic client/server inventory barrier.

## Blocking work before enabling a module

1. Determine how to recognize a local single-player world and obtain a stable,
   current trade-session/merchant identity without trusting stale UI pointers.
2. Resolve the server-side merchant and verify the correct component, trade
   lock, workstation, and trade input state for this exact build.
3. Identify and validate the native offer regeneration and update/synchronization
   path, including ownership and cleanup of existing offers. Run it only on the
   authoritative thread. Do not fake the offers on the client.
4. Wire a user action with proper thread/lifetime handling and fail closed when
   anything cannot be verified; do not clear occupied trade slots.
5. Test actual single-player behavior (including relog and persistence), traded
   and untraded villagers, slot contents, session close/change, remote worlds,
   and Android crash safety on a disposable world. Back up worlds before testing.
