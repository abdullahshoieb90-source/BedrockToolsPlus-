#include "cheststealer.hpp"

#include "core/GameHooks.hpp"
#include "launcher/KeyInjection.hpp"
#include "modules/hud/huditems.hpp"
#include "modules/misc/overlay_toggle_button.hpp"

#include <bedrocktools/events/EventBus.hpp>
#include <bedrocktools/memory/Signatures.hpp>
#include <bedrocktools/sdk/ArmorLedger.hpp>
#include <bedrocktools/sdk/GameBuild.hpp>
#include <bedrocktools/sdk/Memory.hpp>
#include <bedrocktools/sdk/Offsets.hpp>
#include <bedrocktools/sdk/SafeMemory.hpp>
#include <bedrocktools/sdk/client/ContainerScreenController.hpp>
#include <bedrocktools/sdk/render/Block.hpp>
#include <bedrocktools/sdk/world/Actor.hpp>
#include <bedrocktools/sdk/world/Dimension.hpp>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

#if defined(__ANDROID__)
#include <android/log.h>
#define CHESTSTEALER_LOG(...) __android_log_print(ANDROID_LOG_INFO, "ChestStealer", __VA_ARGS__)
#else
#define CHESTSTEALER_LOG(...) ((void)0)
#endif

namespace {

using Clock = std::chrono::steady_clock;
using TimePoint = Clock::time_point;

namespace off = bedrocktools::sdk::offsets;
namespace mem = bedrocktools::sdk::safemem;

using bedrocktools::sdk::BlockPos;
using bedrocktools::sdk::ContainerScreenController;
using bedrocktools::sdk::ItemStack;

constexpr int kMinDelayMs = 1;
constexpr int kMaxDelayMs = 1000;

// The container screen arrives one server round trip after the interaction that
// opened it, so the arming flag lives for a moment instead of being consumed by
// the next event.
constexpr auto kArmWindow = std::chrono::milliseconds(1000);

// After asking the game to close the screen, try the native Escape bridge if
// Android Back did not close it promptly. If neither path works, the session
// ends quietly instead of injecting a key again and again.
constexpr auto kCloseFallbackDelay = std::chrono::milliseconds(350);
constexpr auto kCloseTimeout = std::chrono::milliseconds(1500);

// How often an emptied container is looked at again while its screen stays open
// with Auto Close turned off.
constexpr auto kEmptyInterval = std::chrono::milliseconds(250);

// A block name longer than this is not a block name; the check keeps a garbage
// read out of the string comparison below.
constexpr std::size_t kMaxNameLength = 64;

const std::string& containerCollection() {
    static const std::string collection(ContainerScreenController::ContainerCollection);
    return collection;
}

bool isArmorName(std::string_view name) {
    // All vanilla material variants (including turtle/copper and future
    // materials that follow the same identifiers) share these suffixes.
    // Horse/wolf armor and elytra are equipment too, even though they do not
    // occupy one of the player's four ordinary armor slots.
    return name.ends_with("_helmet") ||
           name.ends_with("_chestplate") ||
           name.ends_with("_leggings") ||
           name.ends_with("_boots") ||
           name.ends_with("_armor") ||
           name == "elytra";
}

bool isKnownToolName(std::string_view name) {
    // maxDamage() below catches normal damageable tools and weapons. These
    // identifier checks are a fallback for a behavior pack (or future build)
    // that reports one of the familiar tool kinds as non-damageable.
    if (name.ends_with("_sword") ||
        name.ends_with("_pickaxe") ||
        name.ends_with("_axe") ||
        name.ends_with("_shovel") ||
        name.ends_with("_hoe") ||
        name.ends_with("_spear")) {
        return true;
    }

    constexpr std::string_view names[] = {
        "bow", "crossbow", "trident", "mace", "shield", "shears",
        "fishing_rod", "flint_and_steel", "brush", "carrot_on_a_stick",
        "warped_fungus_on_a_stick",
    };
    for (const std::string_view known : names) {
        if (name == known) return true;
    }
    return false;
}

enum class ItemCategory {
    Unknown,
    Block,
    Armor,
    Tool,
    Other,
};

// --- Armor strength ---------------------------------------------------------

using cheststealer::ArmorPolicy;
using cheststealer::ArmorScore;
using cheststealer::ArmorSet;
using cheststealer::ArmorSlot;
using cheststealer::ArmorTargets;
using cheststealer::SessionRefusal;
using cheststealer::describeRefusal;
using cheststealer::armorIndex;
using cheststealer::armorScoreOf;
using cheststealer::armorSlotOf;
using cheststealer::isArmorSlot;
using cheststealer::toLower;
using cheststealer::unqualifiedItemName;

// Is this piece one the module moves out of the container?
//
// With the best-armor search on, a piece weaker than the strongest one its slot
// showed stays where it is, and so does a piece that is no better than the one
// that slot already sent to the inventory - so exactly one piece per slot moves
// out, unless a stronger one turns up later and replaces it. With the upgrade
// rule on, a piece that does not beat the one the player wears stays as well.
bool armorIsWanted(const ArmorPolicy& policy,
                   const ArmorTargets& targets,
                   const ArmorSet& worn,
                   bool wornKnown,
                   ArmorSlot slot,
                   const ArmorScore& score,
                   std::string_view identity = {},
                   int identityDamage = 0) {
    // Not one of the four slots the player wears (the elytra, horse and wolf
    // armor, an addon item that only calls itself armor): there is no strength
    // to compare it by, so it is left to the Armor toggle as before.
    if (!isArmorSlot(slot)) return true;

    // Auto Armor handed this exact piece back to the container during this
    // session. Taking it again is the loop the two modules would otherwise
    // run forever, so it stays where it is whatever the policy says.
    if (!identity.empty() &&
        bedrocktools::sdk::armorledger::wasDisposed(identity, identityDamage)) {
        return false;
    }

    if (policy.bestOnly) {
        const std::size_t index = armorIndex(slot);
        if (targets.strongest.known[index] && targets.strongest.score[index].betterThan(score)) {
            return false;
        }
        if (targets.taken.known[index] && !score.betterThan(targets.taken.score[index])) {
            return false;
        }
    }

    if (policy.upgradeOnly) {
        // The armor the player wears could not be read on this build. The
        // option asks for upgrades only, and an unread slot cannot show that
        // anything is one: leaving the piece behind is what was asked for,
        // while taking it would be the opposite. The piece stays.
        if (!wornKnown) return false;
        if (!worn.wouldImprove(slot, score)) return false;
    }
    return true;
}

// Is the container the player just opened the one the armor memory was left in?
// The block and the dimension are what identifies a container; a null dimension
// means the game did not hand one over, so nothing can be matched and the
// session starts from a blank slate.
bool isRememberedChest(bool hasRemembered,
                       const BlockPos& rememberedPosition,
                       const void* rememberedDimension,
                       const BlockPos& position,
                       const void* dimension) {
    if (!hasRemembered || !dimension) return false;
    if (dimension != rememberedDimension) return false;
    return position.x == rememberedPosition.x &&
           position.y == rememberedPosition.y &&
           position.z == rememberedPosition.z;
}

// What a stack is, and - for armor - the slot it would be worn in.
struct ItemClassification {
    ItemCategory category = ItemCategory::Unknown;
    ArmorSlot armorSlot = ArmorSlot::None;
    // The identifier the category was derived from; empty when the item-name
    // lookup is unavailable in this build.
    std::string name;
};

ItemClassification classifyItem(const ItemStack& stack) {
    ItemClassification result;
    if (stack.empty()) return result;

    // mBlock is authoritative and supports custom/future placeable blocks
    // without maintaining a list of hundreds of identifiers.
    if (stack.isBlock()) {
        result.category = ItemCategory::Block;
        return result;
    }

    // Armor must be recognized before maxDamage(): ordinary armor is
    // damageable too and would otherwise be grouped with tools.
    result.name = unqualifiedItemName(stack.rawNameId());
    if (result.name.empty()) return result;
    if (isArmorName(result.name)) {
        // The armor search only compares the four slots the player wears, so
        // this is None for the elytra, horse and wolf armor and any addon item
        // that only calls itself armor. Those keep being taken by the Armor
        // toggle, exactly as they were before the search existed.
        result.armorSlot = armorSlotOf(result.name);
        result.category = ItemCategory::Armor;
        return result;
    }
    if (stack.maxDamage() > 0 || isKnownToolName(result.name)) {
        result.category = ItemCategory::Tool;
        return result;
    }
    result.category = ItemCategory::Other;
    return result;
}

struct ItemFilters {
    bool blocks = true;
    bool armor = true;
    bool tools = true;
    bool other = true;

    bool all() const { return blocks && armor && tools && other; }
};

bool shouldTake(const ItemFilters& filters,
                const ItemStack& stack,
                const ArmorPolicy& armorPolicy,
                ItemClassification& classification) {
    // Preserve the original module behavior, including on a build where
    // item-name resolution is unavailable, when every category is selected and
    // the armor rules are off: nothing has to be classified then.
    if (filters.all() && !armorPolicy.bestOnly && !armorPolicy.upgradeOnly) return !stack.empty();
    if (stack.empty()) return false;

    classification = classifyItem(stack);
    switch (classification.category) {
        case ItemCategory::Block:
            return filters.blocks;
        case ItemCategory::Armor:
            return filters.armor;
        case ItemCategory::Tool:
            return filters.tools;
        case ItemCategory::Other:
            return filters.other;
        case ItemCategory::Unknown:
            // The name lookup is missing in this build, so the stack cannot be
            // classified and - just as importantly - cannot be compared with
            // other armor. With every category selected it is taken the way the
            // original module took it; a selective filter never moves an item it
            // cannot identify.
            return filters.all();
    }
    return false;
}

// What a block name means to this module: a container to empty, and the slots
// the game binds for it.
struct StorageBlock {
    bool storage = false;
    int slots = 0;
    // Chests merge with the chest beside them, which is the one container whose
    // grid is larger than the block's own.
    bool merges = false;
};

// Storage blocks the module empties, with the slot count of their screen. The
// names are the ones the game reports for a block (Storage ESP classifies the
// same set), with the namespace stripped, so a new container kind stays
// harmless until it is listed here.
StorageBlock classifyStorageBlock(std::string_view rawName) {
    constexpr std::string_view kNamespace = "minecraft:";
    std::string_view name = rawName;
    if (name.starts_with(kNamespace)) name.remove_prefix(kNamespace.size());
    if (name.empty()) return {};

    // Copper chests ship as one block per oxidation stage and again per waxed
    // stage ("copper_chest", "exposed_copper_chest", ...).
    if (name == "chest" || name == "trapped_chest" || name == "copper_chest" || name.ends_with("_copper_chest")) {
        return {true, 27, true};
    }
    if (name == "ender_chest" || name == "barrel") return {true, 27, false};
    // Colored boxes are "<color>_shulker_box"; the undyed one has shipped under
    // two names across versions.
    if (name == "shulker_box" || name == "undyed_shulker_box" || name.ends_with("_shulker_box")) {
        return {true, 27, false};
    }
    if (name == "hopper") return {true, 5, false};
    if (name == "dispenser" || name == "dropper") return {true, 9, false};
    return {};
}

// ClientInstance::getLocalPlayer through the vtable. The launcher modules run
// inside the mod library itself, where the BedrockToolsPlus API lookup
// (sdk::ClientInstance::current) resolves nothing, so the same direct call the
// HUD modules make is used here.
void* localPlayer() {
    void* client = bedrocktools::core::gamehooks::clientInstance();
    if (!client) return nullptr;
    void** vtable = nullptr;
    if (!mem::read(client, 0, vtable)) return nullptr;
    void* getLocalPlayer = nullptr;
    if (!mem::read(vtable, off::VTable::ClientInstanceGetLocalPlayer * sizeof(void*),
                   getLocalPlayer)) {
        return nullptr;
    }
    // Never jump through a vtable slot that is not executable game code.
    if (!mem::isGameCode(getLocalPlayer)) return nullptr;
    return reinterpret_cast<void* (*)(void*)>(getLocalPlayer)(client);
}

using BlockSourceGetBlockFn = const void* (*)(void*, const BlockPos*, int);

// The address is cached by the memory module, so the lookup is a table read;
// the static keeps the cast out of the hot path anyway.
BlockSourceGetBlockFn getBlockFunction() {
    static BlockSourceGetBlockFn function = [] () -> BlockSourceGetBlockFn {
        const auto address = bedrocktools::memory::resolve(
            bedrocktools::memory::SignatureId::BlockSourceGetBlock);
        if (address == 0) return nullptr;
        if (!mem::isGameCode(reinterpret_cast<const void*>(address))) return nullptr;
        return reinterpret_cast<BlockSourceGetBlockFn>(address);
    }();
    return function;
}

// The block at one position, or null when the position sits in a region that is
// not loaded (unloaded chunks must not be read).
const void* blockAt(bedrocktools::sdk::Actor* player, const BlockPos& position) {
    const auto getBlock = getBlockFunction();
    if (!player || !getBlock) return nullptr;
    void* dimension = nullptr;
    if (!mem::read(player, off::Actor::mDimension, dimension) || !dimension) return nullptr;
    void* region = nullptr;
    if (!mem::read(dimension, off::Dimension::mBlockSource, region) || !region) return nullptr;
    const void* block = getBlock(region, &position, 0);
    if (!mem::plausibleAddress(block, sizeof(void*))) return nullptr;
    return block;
}

// The name of the block at one position, or an empty string when it cannot be
// read.
//
// Every hop of Block -> BlockType -> NameInfo -> HashedString::mString is a
// field offset taken from one game build. They are followed with checked reads
// so a build that moved them yields no name (and therefore no session) instead
// of faulting on a pointer that means something else there.
std::string blockNameAt(bedrocktools::sdk::Actor* player, const BlockPos& position) {
    const void* block = blockAt(player, position);
    if (!block) return {};

    const void* blockType = nullptr;
    if (!mem::read(block, off::Block::mBlockType, blockType) ||
        !mem::plausibleAddress(blockType, sizeof(void*))) {
        return {};
    }

    const auto* hashedName = reinterpret_cast<const std::byte*>(blockType) +
                             off::BlockType::mNameInfo + off::NameInfo::mFullName +
                             off::HashedString::mString;
    std::string fullName;
    if (!mem::readStdString(hashedName, fullName, kMaxNameLength) || fullName.empty()) return {};
    return toLower(fullName);
}

// Is the block at this position a container this module empties? On the way out
// `slots` holds the number of slots its screen binds - a single chest 27, the
// double chest two blocks make 54, a hopper 5, a dispenser 9.
bool storageBlockAt(bedrocktools::sdk::Actor* player, const BlockPos& position, int& slots) {
    const std::string name = blockNameAt(player, position);
    if (name.empty()) return false;

    const StorageBlock kind = classifyStorageBlock(name);
    if (!kind.storage) return false;
    slots = kind.slots;
    if (!kind.merges) return true;

    constexpr BlockPos kNeighbours[] = {{1, 0, 0}, {-1, 0, 0}, {0, 0, 1}, {0, 0, -1}};
    for (const auto& offset : kNeighbours) {
        const BlockPos neighbour{position.x + offset.x, position.y + offset.y, position.z + offset.z};
        if (blockNameAt(player, neighbour) != name) continue;
        slots = 54;
        break;
    }
    return true;
}

// Is the block at this position a container this module empties?
bool isStorageBlock(bedrocktools::sdk::Actor* player, const BlockPos& position) {
    int slots = 0;
    return storageBlockAt(player, position, slots);
}

bool isBefore(const BlockPos& left, const BlockPos& right) {
    if (left.x != right.x) return left.x < right.x;
    if (left.y != right.y) return left.y < right.y;
    return left.z < right.z;
}

// The identity of the container a storage block belongs to. A chest that merges
// with the block beside it is one container with two blocks, and the player may
// open either half, so the two positions are reduced to the lower one and both
// halves name the same container. Every other storage block keeps its position.
BlockPos containerIdentity(bedrocktools::sdk::Actor* player, const BlockPos& position) {
    BlockPos identity = position;
    const std::string name = blockNameAt(player, position);
    if (name.empty()) return identity;

    const StorageBlock kind = classifyStorageBlock(name);
    if (!kind.storage || !kind.merges) return identity;

    constexpr BlockPos kNeighbours[] = {{1, 0, 0}, {-1, 0, 0}, {0, 0, 1}, {0, 0, -1}};
    for (const auto& offset : kNeighbours) {
        const BlockPos neighbour{position.x + offset.x, position.y + offset.y, position.z + offset.z};
        if (blockNameAt(player, neighbour) != name) continue;
        if (isBefore(neighbour, identity)) identity = neighbour;
    }
    return identity;
}

// Does this screen actually bind the container grid?
//
// On a build whose layout was read, the manager's collection map answers this.
// On any other build that map may not be touched, and a server-opened or
// plugin-served screen has no local block either - which used to mean no
// session at all. The question can still be answered without a single offset:
// the stack accessor is resolved by byte pattern, and the game returns one
// shared "no such collection" object for a collection a screen does not bind.
// Asking for a collection that cannot exist yields that object, so anything
// else coming back from "container_items" is evidence the grid is really there.
//
// An empty container is indistinguishable from a missing collection this way
// and is therefore refused - which costs nothing, because an empty container
// has nothing to take. A crafting table, anvil or trade screen is refused for
// the same reason, which is the point: this is evidence, not an assumption.
bool screenBindsContainer(const ContainerScreenController& controller) {
    if (!controller.valid()) return false;

    // A name no behavior pack and no screen can bind, so whatever comes back
    // is the game's "missing collection" answer on this build.
    static const std::string missingCollection("__bedrocktools_missing__");
    const void* sentinel = controller.stack(missingCollection, 0).native();

    const std::string& collection = containerCollection();
    for (int slot = 0; slot < ContainerScreenController::MaxContainerSlots; ++slot) {
        const ItemStack stack = controller.stack(collection, slot);
        const void* native = stack.native();
        if (!native || native == sentinel) continue;
        // A slot object that is not the missing-collection answer: the screen
        // binds this collection. An occupied slot is the strongest form of
        // that evidence, so it ends the search immediately.
        if (!stack.empty()) return true;
    }
    return false;
}

// How many slots may be accessed on an open container screen?
//
// The native manager's container map and model provide a bound when their
// version-specific layout can be validated. A locally identified storage block
// is the other exact source. For a server/virtual screen whose native manager
// cannot be inspected, the result is only a hard upper bound: the caller never
// reads or moves a slot beyond it, and `exact` stays false. The old
// implementation inferred a size from the highest occupied slot (and defaulted
// every empty container to 27), which is neither a bound nor evidence that the
// collection has those slots.
bedrocktools::sdk::ContainerBounds detectContainerBounds(
    const ContainerScreenController& controller) {
    return controller.bounds(containerCollection());
}

// One piece of armor on a container slot: the slot it would be worn in and how
// strong it is. A slot of ArmorSlot::None marks an item that is not armor.
struct ArmorPiece {
    ArmorSlot slot = ArmorSlot::None;
    ArmorScore score;
    // What the shared armor ledger names this piece by. Auto Armor reads the
    // same two values off the stack, so the two modules agree on which piece
    // is which without sharing a classification.
    std::string rawNameId;
    int damage = 0;
};

// What one look at the container found: which slots hold an item matching the
// enabled item types (and passing the armor rules) and how much is in them.
struct ContainerSnapshot {
    int occupied[ContainerScreenController::MaxContainerSlots]{};
    ArmorPiece armor[ContainerScreenController::MaxContainerSlots]{};
    int stacks = 0;
    int items = 0;

    // The matching slot the next attempt starts at: the first one at or after
    // `from`, wrapping around to the front of the container. A slot that
    // refused a move is skipped that way instead of being retried forever.
    int slotFrom(int from) const {
        if (stacks == 0) return -1;
        for (int index = 0; index < stacks; ++index) {
            if (occupied[index] >= from) return occupied[index];
        }
        return occupied[0];
    }

    // The armor piece that sits at one container slot, for a move that is in
    // flight and has to be remembered once it lands.
    ArmorPiece armorAt(int containerSlot) const {
        for (int index = 0; index < stacks; ++index) {
            if (occupied[index] == containerSlot) return armor[index];
        }
        return {};
    }
};

// Everything one scan of the container needs besides the container itself: the
// item types, the armor rules, and the session's own armor memory.
struct ScanContext {
    ItemFilters filters;
    ArmorPolicy armorPolicy;
    ArmorTargets& targets;
    const ArmorSet& worn;
    // Whether `worn` is an answer at all; see armorIsWanted().
    bool wornKnown = false;
};

// One slot the item filters accept, before the armor rules are applied. The
// strength of an armor piece travels with it, so the whole container can be
// compared before anything is taken: the strongest piece of a slot wins no
// matter where in the grid it sits.
struct Candidate {
    int slot = -1;
    int count = 0;
    ArmorPiece armor;
};

ContainerSnapshot scanContainer(
    const ContainerScreenController& controller,
    int slots,
    const ScanContext& context) {
    const std::string& collection = containerCollection();
    const int limit = std::clamp(slots, 0, ContainerScreenController::MaxContainerSlots);

    Candidate candidates[ContainerScreenController::MaxContainerSlots];
    int candidateCount = 0;
    for (int slot = 0; slot < limit; ++slot) {
        const ItemStack stack = controller.stack(collection, slot);
        ItemClassification classification;
        if (!shouldTake(context.filters, stack, context.armorPolicy, classification)) continue;
        Candidate& candidate = candidates[candidateCount++];
        candidate.slot = slot;
        candidate.count = stack.count();
        if (classification.category == ItemCategory::Armor) {
            candidate.armor.slot = classification.armorSlot;
            // Only a piece that goes into one of the four armor slots has a
            // strength worth reading; the rest is taken without being compared.
            if (isArmorSlot(candidate.armor.slot)) {
                candidate.armor.score = armorScoreOf(stack, classification.name);
                candidate.armor.rawNameId = stack.rawNameId();
                candidate.armor.damage = stack.damage();
            }
        }
    }

    // The container is known in full now, so what each armor slot holds at its
    // strongest is remembered before the weaker pieces are judged against it.
    if (context.armorPolicy.bestOnly) {
        for (int index = 0; index < candidateCount; ++index) {
            const Candidate& candidate = candidates[index];
            if (isArmorSlot(candidate.armor.slot)) {
                context.targets.strongest.remember(candidate.armor.slot, candidate.armor.score);
            }
        }
    }

    ContainerSnapshot snapshot;
    for (int index = 0; index < candidateCount; ++index) {
        const Candidate& candidate = candidates[index];
        if (!armorIsWanted(context.armorPolicy, context.targets, context.worn, context.wornKnown,
                           candidate.armor.slot, candidate.armor.score,
                           candidate.armor.rawNameId, candidate.armor.damage)) {
            continue;
        }
        snapshot.occupied[snapshot.stacks] = candidate.slot;
        snapshot.armor[snapshot.stacks] = candidate.armor;
        ++snapshot.stacks;
        snapshot.items += candidate.count;
    }
    return snapshot;
}

}

ChestStealerModule::ChestStealerModule()
    : Module("ChestStealer",
             "Quick-moves selected item categories from the container you open, with an "
             "option to take only the strongest armor.") {}

namespace {

// The launcher keeps the click callback after registration, so it needs a
// stable way back to the module. The registry owns exactly one instance for
// the process lifetime; the pointer is cleared in the destructor anyway so a
// late event after teardown is a null check rather than a dangling call.
ChestStealerModule* g_chestStealerMod = nullptr;

} // namespace

ChestStealerModule::~ChestStealerModule() {
    // Drop the on-screen keycap before the instance goes away: the launcher
    // holds a copy of the click callback until the button is unregistered.
    pl::modmenu::unregisterButton("cheststealer_toggle");
    if (g_chestStealerMod == this) g_chestStealerMod = nullptr;
}

void ChestStealerModule::onInit() {
    using namespace bedrocktools::events;

    g_chestStealerMod = this;

    // Arming: an interaction with a storage block is the only thing that may
    // start a session.
    bus().subscribe<GameModeActionEvent>([this](auto& event) { onGameModeAction(event); });

    // The container screen itself: the game tells us when it opens and closes,
    // and hands over the screen controller that owns the container.
    bus().subscribe<ScreenStateEvent>([this](auto& event) { onScreenState(event); });

    // Stealing: paced on the game's own update, which runs every frame on the
    // main thread, the thread the container screen is touched on.
    bus().subscribe<ClientInstanceUpdateEvent>([this](auto&) { onUpdate(); });
}

namespace {

// Built once: the launcher caches a rasterized icon per definition, so handing
// it byte-identical SVGs keeps a re-register free.
const std::string& chestKeycap(bool active) {
    static const std::string idle = overlaytoggle::keycapIcon(overlaytoggle::chestGlyph, false);
    static const std::string on = overlaytoggle::keycapIcon(overlaytoggle::chestGlyph, true);
    return active ? on : idle;
}

} // namespace

void ChestStealerModule::syncScreenButton() {
    // The keycap shows `enabled`, the state that actually decides whether a
    // container is emptied -- not masterEnabled. The two only differ while a
    // keybind has the module suspended, and in that case "off" is the truth.
    const int state = m_showScreenButton ? (enabled ? 1 : 0) : -1;
    if (m_buttonAppliedState == state) return;
    m_buttonAppliedState = state;

    const auto plan = overlaytoggle::planButton(m_showScreenButton, enabled,
                                                chestKeycap(false), chestKeycap(true),
                                                0.90f, 0.95f);
    m_buttonRegistered = overlaytoggle::applyButton(
        "cheststealer_toggle", moduleId, "Chest Stealer", "Chest", plan, [] {
            if (!g_chestStealerMod) return;
            g_chestStealerMod->setMasterEnabled(!g_chestStealerMod->masterEnabled);
            // setMasterEnabled only runs onEnable/onDisable when the effective
            // state actually moved; sync unconditionally so the keycap is
            // right even when a keybind is holding the module down.
            g_chestStealerMod->syncScreenButton();
        });
}

bool ChestStealerModule::screenButtonRegistered() const noexcept {
    return m_buttonRegistered;
}

void ChestStealerModule::onMenuRegistered() {
    syncScreenButton();
}

void ChestStealerModule::onEnable() {
    syncScreenButton();
}

void ChestStealerModule::onDisable() {
    endSession();
    syncScreenButton();
}

bool ChestStealerModule::onMenuConfigChanged(std::string_view key, std::string_view value) {
    if (key != "showScreenButton") return false;
    m_showScreenButton = value == "true" || value == "1" || value == "on";
    syncScreenButton();
    return true;
}

void ChestStealerModule::loadConfig(const nlohmann::json& json) {
    Module::loadConfig(json);
    if (json.contains("autoClose")) m_autoClose = json["autoClose"].get<bool>();
    if (json.contains("showScreenButton") && json["showScreenButton"].is_boolean()) {
        m_showScreenButton = json["showScreenButton"].get<bool>();
    }
    if (json.contains("delay")) m_delayMs = std::clamp(json["delay"].get<int>(), kMinDelayMs, kMaxDelayMs);

    bool takeBlocks = m_takeBlocks;
    bool takeArmor = m_takeArmor;
    bool takeTools = m_takeTools;
    bool takeOther = m_takeOther;
    bool bestArmorOnly = m_bestArmorOnly;
    bool armorUpgradeOnly = m_armorUpgradeOnly;
    const bool hasTypeToggles = json.contains("takeBlocks") ||
                                json.contains("takeArmor") ||
                                json.contains("takeTools") ||
                                json.contains("takeOther");

    if (hasTypeToggles) {
        // Each category is independent, so combinations such as Blocks + Armor
        // are possible. Missing keys retain their current/default value.
        if (json.contains("takeBlocks")) takeBlocks = json["takeBlocks"].get<bool>();
        if (json.contains("takeArmor")) takeArmor = json["takeArmor"].get<bool>();
        if (json.contains("takeTools")) takeTools = json["takeTools"].get<bool>();
        if (json.contains("takeOther")) takeOther = json["takeOther"].get<bool>();
    } else if (json.contains("stealMode")) {
        // Migrate the radio value written by the first filtered version. Once
        // saved again, the four independent toggle keys replace stealMode.
        int selected = -1;
        const auto& value = json["stealMode"];
        try {
            if (value.is_number_integer()) {
                selected = value.get<int>();
            } else if (value.is_string()) {
                const std::string text = value.get<std::string>();
                selected = std::stoi(text.substr(0, text.find(',')));
            }
        } catch (...) {
            selected = -1;
        }

        if (selected >= 0 && selected <= 4) {
            takeBlocks = selected == 0 || selected == 1;
            takeArmor = selected == 0 || selected == 2;
            takeTools = selected == 0 || selected == 3;
            takeOther = selected == 0 || selected == 4;
        }
    }

    if (json.contains("bestArmorOnly")) bestArmorOnly = json["bestArmorOnly"].get<bool>();
    if (json.contains("armorUpgradeOnly")) armorUpgradeOnly = json["armorUpgradeOnly"].get<bool>();

    const bool filtersChanged = takeBlocks != m_takeBlocks ||
                                takeArmor != m_takeArmor ||
                                takeTools != m_takeTools ||
                                takeOther != m_takeOther ||
                                bestArmorOnly != m_bestArmorOnly ||
                                armorUpgradeOnly != m_armorUpgradeOnly;
    if (filtersChanged) {
        // A pending move is judged against a snapshot of the previous filter,
        // and the armor rules come with a memory of what the container showed.
        // End that session rather than mixing two selections.
        endSession();
        m_takeBlocks = takeBlocks;
        m_takeArmor = takeArmor;
        m_takeTools = takeTools;
        m_takeOther = takeOther;
        m_bestArmorOnly = bestArmorOnly;
        m_armorUpgradeOnly = armorUpgradeOnly;
    }

    // A stored config can hide the keycap, so re-apply it once the fields are in.
    syncScreenButton();
}

void ChestStealerModule::saveConfig(nlohmann::json& json) {
    Module::saveConfig(json);
    json["autoClose"] = m_autoClose;
    json["delay"] = clampedDelayMs();
    json["takeBlocks"] = m_takeBlocks;
    json["takeArmor"] = m_takeArmor;
    json["takeTools"] = m_takeTools;
    json["takeOther"] = m_takeOther;
    json["bestArmorOnly"] = m_bestArmorOnly;
    json["armorUpgradeOnly"] = m_armorUpgradeOnly;
    json["showScreenButton"] = m_showScreenButton;
}

int ChestStealerModule::clampedDelayMs() const {
    return std::clamp(m_delayMs, kMinDelayMs, kMaxDelayMs);
}

void ChestStealerModule::onGameModeAction(const bedrocktools::events::GameModeActionEvent& event) {
    if (!enabled || m_active) return;
    if (!ContainerScreenController::available()) return;

    // Only the block the player interacts with can open a container screen, and
    // only the ones that hold something to take are of interest: using a tool,
    // placing a block or feeding an animal is not a container.
    if (event.action != bedrocktools::events::GameModeAction::UseItemOn) return;
    if (!event.blockPosition) return;

    auto* player = reinterpret_cast<bedrocktools::sdk::Actor*>(localPlayer());
    if (!player) return;

    const BlockPos position = *static_cast<const BlockPos*>(event.blockPosition);
    if (!isStorageBlock(player, position)) return;

    m_armed = true;
    m_armedAt = Clock::now();
    // The container, not the block that was clicked: both halves of a double
    // chest open the same inventory and are remembered as one container.
    m_armedPosition = containerIdentity(player, position);

    // Bounded to actual storage-block uses, so this says whether the local
    // interaction path fired at all. On a dedicated server a chest often opens
    // from the server's own screen packet with no local UseItemOn, and then
    // this line is simply absent before the screen opens.
    CHESTSTEALER_LOG("armed: used storage block %d %d %d (container %d %d %d)", position.x,
                     position.y, position.z, m_armedPosition.x, m_armedPosition.y,
                     m_armedPosition.z);
}

void ChestStealerModule::onScreenState(const bedrocktools::events::ScreenStateEvent& event) {
    using namespace bedrocktools::events;
    if (event.screen != ScreenKind::Container) return;

    if (event.phase == ScreenPhase::Closed) {
        // Ignore a screen that is not ours; its own close event ends nothing.
        if (m_active && (event.controller == m_controller || !event.controller)) endSession();
        return;
    }

    if (m_active || !enabled) {
        noteRefusedScreen(m_active ? SessionRefusal::SessionActive : SessionRefusal::ModuleDisabled,
                          m_armed, 0, {});
        m_armed = false;
        return;
    }
    if (!event.controller) {
        noteRefusedScreen(SessionRefusal::NoController, m_armed, 0, {});
        return;
    }

    // Determine the slot bound:
    // 1. If armed by a local UseItemOn on a storage block within the arm window,
    //    read the storage block definition directly.
    // 2. Intersect that bound with the native manager's validated collection
    //    bound, or use the manager bound by itself.
    // 3. On dedicated servers (such as CubeCraft) where chests open without a
    //    local UseItemOn event, or where server-side plugins serve
    //    virtual/custom container screens, keep only a hard scan cap when the
    //    native manager is unavailable. The resulting bound is explicitly
    //    marked as not exact and is never derived from occupied slots.
    int blockSlots = 0;
    const bool armedValid = m_armed && (Clock::now() - m_armedAt <= kArmWindow);
    m_armed = false;

    // The dimension the container sits in, for telling it apart from a container
    // that happens to share its coordinates somewhere else.
    const void* dimension = nullptr;
    if (armedValid) {
        auto* player = reinterpret_cast<bedrocktools::sdk::Actor*>(localPlayer());
        if (player) {
            dimension = player->dimension();
            storageBlockAt(player, m_armedPosition, blockSlots);
        }
    }

    const ContainerScreenController controller(event.controller);
    const bedrocktools::sdk::ContainerBounds nativeBounds =
        detectContainerBounds(controller);

    int slots = 0;
    bool exactBounds = false;
    if (blockSlots > 0) {
        if (nativeBounds.exact && nativeBounds.slots == 0) {
            // The manager map was understood and has no bound collection. Do
            // not call into it; the screen is not the storage block we armed.
            noteRefusedScreen(SessionRefusal::ScreenIsNotTheArmedBlock, armedValid, blockSlots,
                              nativeBounds);
            return;
        }
        if (nativeBounds.accessible()) {
            slots = nativeBounds.exact ? std::min(blockSlots, nativeBounds.slots)
                                       : blockSlots;
            exactBounds = true;
        } else {
            slots = blockSlots;
            exactBounds = true;
        }
    } else if (!bedrocktools::sdk::containerAbiTrusted()) {
        // No local storage block, and this build is not one the container
        // offsets were derived from, so the native manager may not be asked
        // for a bound either. This is what a server-opened chest looks like:
        // the server sends the screen without the client running its own
        // UseItemOn, so nothing armed the session.
        //
        // The screen is still asked - without any offset - whether it binds
        // the container grid at all. When it does, the session runs under the
        // defensive cap, exactly as it already does on a verified build whose
        // manager cannot be read: the stack accessor and the quick-move are
        // byte-pattern lookups and do not depend on the build. When it does
        // not, nothing here is a container and the screen is left alone.
        if (!screenBindsContainer(controller)) {
            noteRefusedScreen(SessionRefusal::UnverifiedScreenShowsNoContainer, armedValid,
                              blockSlots, nativeBounds);
            return;
        }
        slots = ContainerScreenController::MaxContainerSlots;
        exactBounds = false;
    } else if (nativeBounds.accessible()) {
        slots = nativeBounds.slots;
        exactBounds = nativeBounds.exact;
    } else if (nativeBounds.exact) {
        noteRefusedScreen(SessionRefusal::ManagerHasNoContainer, armedValid, blockSlots,
                          nativeBounds);
        return;
    }

    slots = std::clamp(slots, 0, ContainerScreenController::MaxContainerSlots);
    if (slots <= 0) {
        noteRefusedScreen(SessionRefusal::EmptyBound, armedValid, blockSlots, nativeBounds);
        return;
    }

    // A fresh visit starts with a clean ledger: nothing in the inventory has
    // come out of *this* container yet, so Auto Armor's Clean Up rule has
    // nothing in scope until a move actually lands.
    bedrocktools::sdk::armorledger::clearSession();

    m_controller = event.controller;
    m_active = true;
    m_slots = slots;
    m_boundsExact = exactBounds;
    m_closing = false;
    m_closeFallbackSent = false;
    m_sawItems = false;
    m_preferredSlot = 0;
    m_refusedSlots = 0;
    m_pending = false;
    m_pendingArmorSlot = ArmorSlot::None;

    // The armor rules remember what a container showed and what it already sent
    // to the inventory. Reopening that very container picks the memory up, so
    // the weaker pieces the earlier visit left behind stay behind instead of the
    // module working its way down the container one visit at a time; a piece
    // that beats what the container already gave is still taken. Any other
    // container - and a screen the module cannot tie to a block, such as a
    // server-side virtual one - starts from a blank slate.
    // Only a locally identified block is allowed to carry the armor memory.
    // A server/virtual screen with no block identity starts blank even when it
    // happens to open while an old arm flag is still set.
    m_sessionIdentified = armedValid && dimension != nullptr && blockSlots > 0;
    const bool sameChest = m_sessionIdentified &&
                           isRememberedChest(m_hasRememberedChest,
                                             m_rememberedChestPosition,
                                             m_rememberedChestDimension,
                                             m_armedPosition,
                                             dimension);
    m_armorTargets = sameChest ? m_rememberedArmor : ArmorTargets{};
    m_wornArmor.reset();

    // From here on this container is the one the module remembers, whether it
    // was already known or is being seen for the first time.
    if (m_sessionIdentified) {
        m_hasRememberedChest = true;
        m_rememberedChestPosition = m_armedPosition;
        m_rememberedChestDimension = dimension;
        m_rememberedArmor = m_armorTargets;
    }

    m_nextStepAt = Clock::now();
    m_lastRefusal = SessionRefusal::None;
    m_movesRequested = 0;
    m_movesApplied = 0;

    // One line per session, so a crash report or a "it does nothing" report
    // says which build was detected and which bound the session is running
    // on, instead of having to guess.
    const bedrocktools::sdk::GameBuild build = bedrocktools::sdk::currentGameBuild();
    CHESTSTEALER_LOG(
        "session: build %d.%d.%d.%d (known=%d, container ABI verified=%d), slots=%d exact=%d, "
        "local block=%d, identified=%d",
        build.major, build.minor, build.patch, build.revision, build.known ? 1 : 0,
        bedrocktools::sdk::containerAbiTrusted() ? 1 : 0, m_slots, m_boundsExact ? 1 : 0,
        blockSlots, m_sessionIdentified ? 1 : 0);
}

// The counterpart of that line for every screen the module turns away. Without
// it a refusal left no trace at all, so a report of "nothing happens on
// servers" could not be told apart from a module that never received the
// screen event in the first place.
void ChestStealerModule::noteRefusedScreen(SessionRefusal reason,
                                           bool armedValid,
                                           int blockSlots,
                                           bedrocktools::sdk::ContainerBounds nativeBounds) {
    m_lastRefusal = reason;

    // The log macro compiles away off Android, where these are then unused.
    (void)armedValid;
    (void)blockSlots;
    (void)nativeBounds;

    const bedrocktools::sdk::GameBuild build = bedrocktools::sdk::currentGameBuild();
    (void)build;
    CHESTSTEALER_LOG(
        "no session: %s | build %d.%d.%d.%d (known=%d, container ABI verified=%d), enabled=%d, "
        "armed=%d, local block slots=%d, manager bound=%d exact=%d, native entry points=%d",
        describeRefusal(reason), build.major, build.minor, build.patch, build.revision,
        build.known ? 1 : 0, bedrocktools::sdk::containerAbiTrusted() ? 1 : 0, enabled ? 1 : 0,
        armedValid ? 1 : 0, blockSlots, nativeBounds.slots, nativeBounds.exact ? 1 : 0,
        ContainerScreenController::available() ? 1 : 0);
}

void ChestStealerModule::onUpdate() {
    if (!enabled || !m_active || !m_controller) return;

    const TimePoint now = Clock::now();
    if (m_closing) {
        // The game closes the screen and reports it; that event ends the
        // session. When the launcher accepted the Back dispatch but the screen
        // is still open a moment later, send it once more before timing out.
        // A successful native manager close marks the fallback as spent, so
        // this cannot fire behind the game's own close.
        if (!m_closeFallbackSent && now - m_closingAt > kCloseFallbackDelay) {
            m_closeFallbackSent = true;
            bedrocktools::launcher::injectGameKey(bedrocktools::launcher::GameKeyEscape);
        }
        if (now - m_closingAt > kCloseTimeout) endSession();
        return;
    }
    if (now < m_nextStepAt) return;
    step();
}

// Reads the armor the player wears, so the upgrade rule can compare a piece in
// the container against the piece it would replace. The four slots come from the
// game's own equipment component through the same accessor the Armor HUD draws
// from, and every piece is matched to its slot by identifier, so the order the
// game keeps them in does not matter. When the game exposes no equipment, the
// rule simply finds no worn piece and the best armor is taken - it never blocks
// a take on a missing read.
void ChestStealerModule::refreshWornArmor() {
    m_wornArmor.reset();
    m_wornArmorKnown = false;
    if (!m_armorUpgradeOnly) return;

    auto* player = localPlayer();
    if (!player) return;

    // The equipment component is reached through Actor::mEntityContext, and
    // the entity context holds two references before the entity id. Those two
    // words are read and checked first: on a build that moved the field they
    // are not plausible pointers, so the walk stops here instead of handing a
    // garbage registry to the component lookup.
    //
    // The walk itself is the one the Armor HUD already performs on every build
    // - the component is found by type, not by offset, and the container walk
    // validates its own bounds, stride and alignment before reading a slot.
    // Gating it on the verified build list, as this did, meant the Armor
    // Upgrade rule silently compared against nothing on any other build, so
    // every piece looked like an upgrade and all armor was taken: the exact
    // opposite of what the option asks for.
    void* registry = nullptr;
    void* enttRegistry = nullptr;
    if (!mem::read(player, off::Actor::mEntityContext, registry) ||
        !mem::plausibleAddress(registry, sizeof(void*))) {
        return;
    }
    if (!mem::read(player, off::Actor::mEntityContext + sizeof(void*), enttRegistry) ||
        !mem::plausibleAddress(enttRegistry, sizeof(void*))) {
        return;
    }

    const bedrocktools::huditems::EquipmentStacks equipment =
        bedrocktools::huditems::getEquipmentStacks(player);
    // Whether the four worn slots could be read at all. "Nothing worn" and
    // "could not read" are different answers and the rule below treats them
    // differently.
    m_wornArmorKnown = equipment.armorContainerRead;
    if (!m_wornArmorKnown) return;

    for (void* stack : equipment.armor) {
        const ItemStack worn(stack);
        if (worn.empty()) continue;
        const std::string name = unqualifiedItemName(worn.rawNameId());
        const ArmorSlot slot = armorSlotOf(name);
        if (!isArmorSlot(slot)) continue;
        m_wornArmor.remember(slot, armorScoreOf(worn, name));
    }
}

void ChestStealerModule::step() {
    const ContainerScreenController controller(m_controller);
    refreshWornArmor();

    const ItemFilters filters{m_takeBlocks, m_takeArmor, m_takeTools, m_takeOther};
    const ScanContext context{
        filters,
        ArmorPolicy{m_bestArmorOnly, m_armorUpgradeOnly},
        m_armorTargets,
        m_wornArmor,
        m_wornArmorKnown,
    };
    const ContainerSnapshot before = scanContainer(controller, m_slots, context);
    if (before.stacks > 0) m_sawItems = true;

    // Judge the previous move first: the client may apply it right away or a
    // moment later, so its result is only read now.
    if (m_pending) {
        m_pending = false;
        const bool progressed = before.items < m_pendingItems || before.stacks < m_pendingStacks;
        if (progressed) {
            ++m_movesApplied;
            m_refusedSlots = 0;
            m_preferredSlot = m_pendingSlot;
            if (m_pendingArmorSlot != ArmorSlot::None) {
                // What that slot sent to the inventory is remembered now, so
                // anything weaker - and a spare that is exactly as strong -
                // stays in the container. The snapshot above was read while the
                // piece was still in flight, so the container is looked at once
                // more before the next piece is picked.
                m_armorTargets.taken.remember(m_pendingArmorSlot, m_pendingArmorScore);
                // Auto Armor's Clean Up rule only gives away armor that came
                // out of a container during this session; this is where that
                // becomes true of this piece.
                if (!m_pendingArmorName.empty()) {
                    bedrocktools::sdk::armorledger::recordArrived(
                        m_pendingArmorName, m_pendingArmorDamage);
                }
                m_pendingArmorSlot = ArmorSlot::None;
                m_pendingArmorName.clear();
                m_nextStepAt = Clock::now() + std::chrono::milliseconds(clampedDelayMs());
                return;
            }
        } else if (before.stacks > 0) {
            ++m_refusedSlots;
            if (m_refusedSlots >= before.stacks) {
                // Every matching slot refused the quick-move: the inventory
                // cannot take any more of the selected category, the same
                // "full" condition the original stops on.
                if (m_autoClose) requestClose();
                else endSession();
                return;
            }
            m_preferredSlot = before.slotFrom(m_pendingSlot + 1);
        }
        // Whatever this move was, it is judged now; the armor slot it may have
        // belonged to is carried over below when a new move starts.
        m_pendingArmorSlot = ArmorSlot::None;
    }

    if (before.stacks == 0) {
        if (!m_sawItems) {
            // The container had no item matching the enabled types when its
            // screen opened. Leave a screen the module never worked on exactly
            // as the player opened it, even if non-matching items are present.
            endSession();
            return;
        }
        if (m_autoClose) {
            // Every matching item was taken. Non-matching stacks deliberately
            // remain in the container and do not prevent Auto Close.
            requestClose();
            return;
        }
        // Auto Close off: keep looking at the open container instead of ending
        // the session, so matching items the player puts in afterwards are
        // taken too.
        m_refusedSlots = 0;
        m_nextStepAt = Clock::now() + kEmptyInterval;
        return;
    }

    const int slot = before.slotFrom(m_preferredSlot);
    if (slot < 0) {
        endSession();
        return;
    }

    if (!controller.autoPlace(containerCollection(), slot)) {
        // The quick-move is not resolvable in this build: stop instead of
        // spinning on the same slot, and leave the screen as it is.
        endSession();
        return;
    }

    const ArmorPiece piece = before.armorAt(slot);
    ++m_movesRequested;
    m_pending = true;
    m_pendingSlot = slot;
    m_pendingStacks = before.stacks;
    m_pendingItems = before.items;
    m_pendingArmorSlot = piece.slot;
    m_pendingArmorScore = piece.score;
    m_pendingArmorName = piece.rawNameId;
    m_pendingArmorDamage = piece.damage;
    m_nextStepAt = Clock::now() + std::chrono::milliseconds(clampedDelayMs());
}

void ChestStealerModule::requestClose() {
    m_closing = true;
    m_closeFallbackSent = false;
    m_closingAt = Clock::now();

    // Primary path: the game's own manager close, on the screen controller
    // that was resolved for this session. It uses the same manager vtable slot
    // AutoArmor hooks for ordinary container closure.
    const ContainerScreenController controller(m_controller);
    if (controller.close()) {
        // The manager owns the close now. The delayed key fallback is only for
        // the launcher path below; injecting Escape after a successful native
        // close could hit a different screen that opened in the meantime.
        m_closeFallbackSent = true;
        return;
    }

    // Fallback: the launcher's Back dispatch. Android refuses a key dispatch
    // from anywhere but its UI thread, and this runs on the game's update
    // thread, so the fallback cannot succeed from here - it is kept for a
    // caller that does run on the UI thread. On a build the manager layout was
    // not read from, that leaves no way to close the screen, and saying so is
    // better than the session ending with no trace of why the container stayed
    // open.
    if (!bedrocktools::launcher::closeGameScreen()) {
        CHESTSTEALER_LOG(
            "auto close unavailable: container ABI verified=%d (native manager close %s), "
            "launcher Back refused - it is dispatched on Android's UI thread and this runs on "
            "the game thread. The container stays open; everything that could be taken was.",
            bedrocktools::sdk::containerAbiTrusted() ? 1 : 0,
            bedrocktools::sdk::containerAbiTrusted() ? "was tried and declined" : "not available");
        endSession();
    }
}

void ChestStealerModule::endSession() {
    // Closes the pair with the session line: a session that asked for moves but
    // got none applied is a server refusing the transfers, which is a different
    // problem from a session that never started.
    if (m_active) {
        CHESTSTEALER_LOG(
            "session end: slots=%d exact=%d identified=%d, moves requested=%d applied=%d, "
            "slots refused in a row=%d, saw matching items=%d",
            m_slots, m_boundsExact ? 1 : 0, m_sessionIdentified ? 1 : 0, m_movesRequested,
            m_movesApplied, m_refusedSlots, m_sawItems ? 1 : 0);
    }

    m_active = false;
    m_controller = nullptr;
    m_slots = 0;
    m_boundsExact = false;
    m_closing = false;
    m_closeFallbackSent = false;
    m_armed = false;
    m_sawItems = false;
    m_pending = false;
    m_pendingSlot = -1;
    m_pendingStacks = 0;
    m_pendingItems = 0;
    m_pendingArmorSlot = ArmorSlot::None;
    m_pendingArmorName.clear();
    m_pendingArmorDamage = 0;
    m_preferredSlot = 0;
    m_refusedSlots = 0;
    m_movesRequested = 0;
    m_movesApplied = 0;

    // What this visit learned about the container it worked on is kept for the
    // next visit to that same container.
    if (m_sessionIdentified) m_rememberedArmor = m_armorTargets;

    m_sessionIdentified = false;
    m_armorTargets.reset();
    m_wornArmor.reset();
    m_nextStepAt = TimePoint{};

    // The shared ledger only ever describes the container visit in progress.
    bedrocktools::sdk::armorledger::clearSession();
}
