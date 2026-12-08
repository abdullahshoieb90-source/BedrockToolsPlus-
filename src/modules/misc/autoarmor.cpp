#include "autoarmor.hpp"

#include "core/memory/Hooks.hpp"
#include "overlay_toggle_button.hpp"
#include <bedrocktools/events/EventBus.hpp>
#include <bedrocktools/events/LocalPlayerTickEvent.hpp>
#include <bedrocktools/events/ScreenStateEvent.hpp>
#include <bedrocktools/memory/Signatures.hpp>
#include <bedrocktools/sdk/ArmorLedger.hpp>
#include <bedrocktools/sdk/Offsets.hpp>
#include <pl/memory/Vtable.hpp>

#if __has_include(<entt/entt.hpp>)
#include <bedrocktools/sdk/input/MoveInput.hpp>
#include <bedrocktools/sdk/world/EquipmentComponent.hpp>
#define BEDROCKTOOLS_AUTOARMOR_USE_ENTT 1
#endif

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <string_view>

// Diagnostics for logcat, the only channel available on a phone.
//
// A drop that does not happen leaves no visible trace: the piece simply stays
// in the inventory. Every gate on the drop path now names itself when it turns
// a screen away, and the module logs that reason once per manager rather than
// once per frame, so a logcat capture says which check stopped the drop on a
// real device. Compiled out on the host, where the tests run.
#if defined(__ANDROID__)
#include <android/log.h>
#define AUTOARMOR_LOG(...) __android_log_print(ANDROID_LOG_INFO, "AutoArmor", __VA_ARGS__)
#else
#define AUTOARMOR_LOG(...) ((void)sizeof((__VA_ARGS__, 0)))
#endif

#if defined(__linux__) || defined(__ANDROID__)
#include <sys/syscall.h>
#include <sys/uio.h>
#include <unistd.h>
#endif

AutoArmorModule* g_autoArmorMod = nullptr;

namespace {

namespace off = bedrocktools::sdk::offsets;
namespace aa = bedrocktools::autoarmor;

constexpr const char* kMinecraftLibrary = "libminecraftpe.so";
// Strip ARM64 TBI / Android Scudo / MTE pointer tag bits [63:56].
constexpr std::uintptr_t kTbiAddressMask = 0x00FFFFFFFFFFFFFFULL;
constexpr std::size_t kMaxContainerSlots = 64;
constexpr std::size_t kMaxEnchantEntries = 32;
constexpr std::uint64_t kContainerTickStaleMs = 350ULL;
constexpr std::uint32_t kHandSlotMainhand = 0u;

// Exact Android ARM64 libc++ std::string (24 bytes) layout, verified from
// HumanoidArmorItem[95] (0x107A088C) and ContainerManagerController[9] (0x1012C714):
//   SSO  (len <= 22): byte[0] = (len << 1), byte[1..len] = chars, byte[len+1] = '\0'
//   Long (len >  22): qword[0] = ((len + 1) | 1), qword[1] = len, qword[2] = const char*
// Non-owning for >22-byte static literals so there is ZERO cross-allocator coupling
// with libminecraftpe.so (ContainerManagerController takes `const SlotData&` read-only).
struct alignas(8) LibcxxStringBox {
    std::uint8_t raw[24]{};

    explicit LibcxxStringBox(std::string_view literal) noexcept {
        if (literal.size() <= 22) {
            raw[0] = static_cast<std::uint8_t>(literal.size() << 1);
            if (!literal.empty()) {
                std::memcpy(raw + 1, literal.data(), literal.size());
            }
            raw[1 + literal.size()] = 0;
        } else {
            const std::uint64_t capWord = (static_cast<std::uint64_t>(literal.size() + 1) | 1ULL);
            const std::uint64_t sizeWord = static_cast<std::uint64_t>(literal.size());
            const std::uint64_t ptrWord = reinterpret_cast<std::uintptr_t>(literal.data());
            std::memcpy(raw + 0, &capWord, sizeof(capWord));
            std::memcpy(raw + 8, &sizeWord, sizeof(sizeWord));
            std::memcpy(raw + 16, &ptrWord, sizeof(ptrWord));
        }
    }
};

struct BedrockSlotData {
    LibcxxStringBox collectionName;
    int collectionIndex = 0;
    int _pad = 0;

    BedrockSlotData(std::string_view name, int index) noexcept
        : collectionName(name), collectionIndex(index), _pad(0) {}
};

static_assert(sizeof(LibcxxStringBox) == 0x18);
static_assert(offsetof(BedrockSlotData, collectionIndex) == off::Inventory::SlotDataCollectionIndex);
static_assert(sizeof(BedrockSlotData) == 0x20);

struct NbtTreeKey {
    const char* data;
    std::size_t len;
};

using NbtTreeFindFn = void* (*)(void* treeRoot, const NbtTreeKey* key);
using ItemStackBaseGetRawNameIdFn = std::string (*)(void* stack);
using ItemStackBaseGetDamageValueFn = short (*)(void* stack);
using ItemGetMaxDamageFn = short (*)(void* item);
using ItemGetDescriptionIdFn = const std::string& (*)(const void* item);
using PlayerGetItemUseDurationFn = int (*)(void* player);
using GameModeUseItemFn = bool (*)(void* gameMode, void* itemStack, std::uint32_t handSlot);

using ContainerScreenTickFn = std::uint32_t (*)(void* screenController);
using ContainerManagerCloseFn = void (*)(void* manager);
using ContainerManagerGetTakeableFn = const void* (*)(void* manager, const BedrockSlotData& slot);
using ContainerManagerHandleTakeAllFn = bool (*)(void* manager, const BedrockSlotData& dst, const BedrockSlotData& src);
using ContainerManagerHandlePlaceOneFn = bool (*)(void* manager, const BedrockSlotData& src, const BedrockSlotData& dst);
using ContainerManagerHandleSwapFn = bool (*)(void* manager, const BedrockSlotData& slotA, const BedrockSlotData& slotB);

// ContainerManagerController::handleDrop(SlotData const& srcSlot,
//                                        ItemTransferAmount const transferAmount).
//
// ItemTransferAmount is a 12-byte tagged value on the supported ARM64 client:
//     +0x00  int   value        (the amount, or the TakeType/PlaceType ordinal)
//     +0x04  int   tag          (ItemTransferAmountTag: RequestAmount = 0,
//                                TakeType = 1, PlaceType = 2)
//     +0x08  bool  hasLimit     (only read for RequestAmount)
// Only RequestAmount with the whole stack is used here: "take everything out
// of this slot", which is the player's own drop-the-stack gesture. The other
// two tags name relative-move semantics whose exact meaning is not verified,
// so the drop path never builds them.
using ItemTransferAmountTag = std::int32_t;
constexpr ItemTransferAmountTag kTransferTagRequestAmount = 0;
constexpr ItemTransferAmountTag kTransferTagTakeType = 1;
constexpr ItemTransferAmountTag kTransferTagPlaceType = 2;

struct alignas(4) ItemTransferAmountBox {
    std::int32_t value = 0;
    ItemTransferAmountTag tag = kTransferTagRequestAmount;
    std::uint8_t hasLimit = 0;
};

static_assert(sizeof(ItemTransferAmountBox) == 12, "ItemTransferAmount ABI");
static_assert(offsetof(ItemTransferAmountBox, tag) == 4, "ItemTransferAmount ABI");

// The header declares this parameter BY VALUE
//     handleDrop(SlotData const& srcSlot, ItemTransferAmount const transferAmount)
// but ItemTransferAmount has a destructor and a copy constructor, which makes it
// non-trivial for the purpose of calls -- and both AAPCS64 and the x86-64 C++
// ABI pass such a type as a pointer to a caller-owned temporary. So the
// reference below is what the game actually receives; declaring the parameter
// by value here would agree with the source text and disagree with the wire.
//
// Checked by compiling the by-value declaration for aarch64: the parameter
// arrives as `[DW_OP_deref] $x1`, a pointer, not as two registers.
// scripts/verify_handle_drop.py reports the same shape from a real library.
using ContainerManagerHandleDropFn = bool (*)(void* manager,
                                              const BedrockSlotData& srcSlot,
                                              const ItemTransferAmountBox& transferAmount);

// Resolved game function pointers.
NbtTreeFindFn s_nbtTreeFind = nullptr;
ItemStackBaseGetRawNameIdFn s_getRawNameId = nullptr;
ItemStackBaseGetDamageValueFn s_getDamageValue = nullptr;
std::uintptr_t s_craftingManagerDtor = 0;
std::uintptr_t s_baseManagerDtor = 0;
std::uintptr_t s_gameModeUseItemFn = 0;
std::uintptr_t s_survivalModeUseItemFn = 0;

// The ContainerManagerController implementations this SDK's slot table was
// derived from. Resolving them lets the drop path prove that a manager's
// vtable really is the table those slots describe before it calls a slot that
// no signature covers (handleDrop).
std::uintptr_t s_managerGetTakeableFn = 0;
std::uintptr_t s_managerTakeAllFn = 0;
std::uintptr_t s_managerPlaceOneFn = 0;
std::uintptr_t s_managerSwapFn = 0;
// handleDrop itself, resolved from the base class's table. It is used as a
// layout witness only: the check compares the *difference* between it and
// getTakeableItemStackBase, never the address the manager actually carries.
std::uintptr_t s_managerDropFn = 0;

// Native container screen / manager hooks.
ContainerScreenTickFn s_containerTickOrig = nullptr;
ContainerScreenTickFn s_craftingTickOrig = nullptr;
ContainerManagerCloseFn s_containerCloseOrig = nullptr;
bedrocktools::hooks::Handle s_containerTickHook = nullptr;
bedrocktools::hooks::Handle s_craftingTickHook = nullptr;
bedrocktools::hooks::Handle s_containerCloseHook = nullptr;

thread_local bool s_inContainerTick = false;

AutoArmorModule::ClockFn s_clockOverride = nullptr;
AutoArmorModule::ArmorContainerFn s_armorContainerOverride = nullptr;

// What armor the player already carried when this container screen opened.
//
// Clean Up may only give away armor that arrived during the visit, and Auto
// Armor has to establish that on its own: Chest Stealer ships as a separate
// .so, so the shared ledger it writes into is a different copy of the globals
// from the one linked here and is always empty as far as this module is
// concerned. A baseline taken from the player's own slots needs no other
// module at all, and also covers armor the player looted by hand.
//
// Identity is the same (rawNameId, damage) pair the ledger uses, counted:
// holding three identical helmets and looting a fourth puts exactly one of
// them in scope.
struct InventoryBaseline {
    struct Entry {
        std::string name;
        int damage = 0;
        int count = 0;
    };

    void* manager = nullptr;  // the visit this baseline belongs to
    std::array<Entry, aa::kTotalInventorySlots> entries{};
    std::size_t size = 0;

    void reset() {
        manager = nullptr;
        for (auto& entry : entries) entry = Entry{};
        size = 0;
    }

    int countOf(const std::string& name, int damage) const {
        for (std::size_t i = 0; i < size; ++i) {
            if (entries[i].name == name && entries[i].damage == damage) return entries[i].count;
        }
        return 0;
    }

    void add(const std::string& name, int damage, int howMany = 1) {
        if (name.empty() || howMany <= 0) return;
        for (std::size_t i = 0; i < size; ++i) {
            if (entries[i].name == name && entries[i].damage == damage) {
                entries[i].count += howMany;
                return;
            }
        }
        if (size >= entries.size()) return;  // more identities than slots: impossible
        entries[size].name = name;
        entries[size].damage = damage;
        entries[size].count = howMany;
        ++size;
    }
};

// Why the ground drop did not happen for a screen.
//
// The drop path is a chain of early returns, and a refusal used to leave no
// trace: the piece simply stayed and the player saw "nothing happens". Each of
// those returns now reports which check it was, and the screen tick logs the
// answer once per manager. That makes a logcat capture decisive instead of
// guesswork.
enum class DropGate {
    None,                 // a piece was dropped
    NothingNotWorn,       // every piece in the inventory is being worn
    FeatureOff,           // Drop Armor On Ground is off
    MapUnreadable,        // the manager's collection map could not be read
    NoCursorCollection,   // no cursor_items: the screen layout is unknown
    CursorOccupied,       // the player is holding something
    NoTrackedPlayer,      // the local player has not been seen yet
    ArmorSlotsUnreadable, // no armor_items stack answered at all
    InventoryScanFailed,  // no inventory collection answered
    OnlyWornPieces,       // every candidate matches a piece being worn
    UnclassifiedInventory,// nothing in the inventory was recognised as armour
    DropRefused,          // the transfer itself was refused
};

inline const char* describeDropGate(DropGate gate) noexcept {
    switch (gate) {
        case DropGate::None:                 return "dropped";
        case DropGate::NothingNotWorn:       return "nothing in the inventory is spare armor";
        case DropGate::FeatureOff:           return "Drop Armor On Ground is off";
        case DropGate::MapUnreadable:        return "the manager's collection map was unreadable";
        case DropGate::NoCursorCollection:   return "cursor_items is absent, so the layout is unknown";
        case DropGate::CursorOccupied:       return "something is held on the cursor";
        case DropGate::NoTrackedPlayer:      return "the local player has not been seen";
        case DropGate::ArmorSlotsUnreadable: return "armor_items answered no stack";
        case DropGate::InventoryScanFailed:  return "no inventory collection answered";
        case DropGate::OnlyWornPieces:       return "every candidate is a piece being worn";
        case DropGate::UnclassifiedInventory:return "no inventory piece was recognised as armour";
        case DropGate::DropRefused:          return "the transfer was refused";
    }
    return "unknown";
}

struct RuntimeState {
    void* trackedPlayer = nullptr;
    std::size_t gameModeOffset = 0;
    bool gameModeScanDone = false;
    int containerDepth = 0;
    int chatDepth = 0;
    bool sawContainerTick = false;
    std::uint64_t lastContainerTickMs = 0;
    void* activeScreenController = nullptr;
    void* activeManager = nullptr;
    void* rejectedManager = nullptr;
    // The last ground-drop refusal, so logcat says it once per manager rather
    // than once per frame.
    void* lastDropGateManager = nullptr;
    DropGate lastDropGate = DropGate::FeatureOff;
    aa::CooldownTracker cooldown{};
    aa::HotbarEquipStateMachine hotbarSm{};
    InventoryBaseline containerBaseline{};
};

std::mutex s_stateMutex;
RuntimeState s_state{};

std::uint64_t steadyNowMs() noexcept {
    if (s_clockOverride) return s_clockOverride();
    const auto now = std::chrono::steady_clock::now().time_since_epoch();
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(now).count());
}

std::uintptr_t untagAddress(const void* ptr) noexcept {
    return reinterpret_cast<std::uintptr_t>(ptr) & kTbiAddressMask;
}

std::uintptr_t untagAddress(std::uintptr_t addr) noexcept {
    return addr & kTbiAddressMask;
}

bool isValidPtr(const void* ptr) noexcept {
    return untagAddress(ptr) >= 0x10000ULL;
}

template <typename T>
bool safeReadProbe(const void* source, T& destination) noexcept {
    const std::uintptr_t addr = untagAddress(source);
    if (addr < 0x10000ULL || (addr % alignof(T)) != 0) return false;
#if defined(__linux__) || defined(__ANDROID__)
    iovec local{&destination, sizeof(T)};
    iovec remote{reinterpret_cast<void*>(addr), sizeof(T)};
    const long n = ::syscall(__NR_process_vm_readv, ::getpid(), &local, 1, &remote, 1, 0L);
    return n == static_cast<long>(sizeof(T));
#else
    std::memcpy(&destination, reinterpret_cast<const void*>(addr), sizeof(T));
    return true;
#endif
}

template <typename T>
bool readValue(const void* source, T& destination) noexcept {
    if (!isValidPtr(source)) return false;
    std::memcpy(&destination, source, sizeof(T));
    return true;
}

template <typename T>
bool readField(const void* object, std::size_t offset, T& destination) noexcept {
    if (!isValidPtr(object)) return false;
    const auto* base = static_cast<const std::byte*>(object);
    std::memcpy(&destination, base + offset, sizeof(T));
    return true;
}

template <typename T>
bool writeField(void* object, std::size_t offset, const T& value) noexcept {
    if (!isValidPtr(object)) return false;
    auto* base = static_cast<std::byte*>(object);
    std::memcpy(base + offset, &value, sizeof(T));
    return true;
}

void** readVtable(const void* object) noexcept {
    void** vtable = nullptr;
    if (!readValue(object, vtable) || !isValidPtr(vtable)) return nullptr;
    return vtable;
}

void* readVtableSlot(const void* object, std::size_t slot) noexcept {
    void** vtable = readVtable(object);
    if (!vtable) return nullptr;
    void* fn = nullptr;
    if (!readValue(vtable + slot, fn) || !isValidPtr(fn)) return nullptr;
    return fn;
}

bool isActorRemoved(const void* actor) noexcept {
    std::uint8_t removed = 0;
    if (!readField(actor, off::Actor::mRemoved, removed)) return true;
    return removed != 0;
}

void ensureSignaturesResolved() noexcept {
    if (!s_nbtTreeFind) {
        s_nbtTreeFind = reinterpret_cast<NbtTreeFindFn>(
            bedrocktools::memory::resolve(bedrocktools::memory::SignatureId::NbtTreeFind));
    }
    if (!s_getRawNameId) {
        s_getRawNameId = reinterpret_cast<ItemStackBaseGetRawNameIdFn>(
            bedrocktools::memory::resolve(bedrocktools::memory::SignatureId::ItemStackBaseGetRawNameId));
    }
    if (!s_getDamageValue) {
        s_getDamageValue = reinterpret_cast<ItemStackBaseGetDamageValueFn>(
            bedrocktools::memory::resolve(bedrocktools::memory::SignatureId::ItemStackBaseGetDamageValue));
    }
    if (!s_craftingManagerDtor) {
        s_craftingManagerDtor = pl::memory::resolveVtableFunction(
            "34CraftingContainerManagerController", 0, kMinecraftLibrary);
    }
    if (!s_baseManagerDtor) {
        s_baseManagerDtor = pl::memory::resolveVtableFunction(
            "26ContainerManagerController", 0, kMinecraftLibrary);
    }
    if (!s_gameModeUseItemFn) {
        s_gameModeUseItemFn = pl::memory::resolveVtableFunction(
            "8GameMode", off::VTable::GameModeUseItem, kMinecraftLibrary);
    }
    if (!s_survivalModeUseItemFn) {
        s_survivalModeUseItemFn = pl::memory::resolveVtableFunction(
            "12SurvivalMode", off::VTable::GameModeUseItem, kMinecraftLibrary);
    }
    // Only needed to validate a manager before a drop; the transfer slots this
    // module already calls carry signatures of their own. Resolved from the
    // base class's own vtable, so a manager that inherits the base
    // implementation matches and a subclass that overrides does not.
    if (!s_managerGetTakeableFn) {
        s_managerGetTakeableFn = pl::memory::resolveVtableFunction(
            "26ContainerManagerController",
            off::VTable::ContainerManagerControllerGetTakeableItemStackBase,
            kMinecraftLibrary);
    }
    if (!s_managerTakeAllFn) {
        s_managerTakeAllFn = pl::memory::resolveVtableFunction(
            "26ContainerManagerController",
            off::VTable::ContainerManagerControllerHandleTakeAll, kMinecraftLibrary);
    }
    if (!s_managerPlaceOneFn) {
        s_managerPlaceOneFn = pl::memory::resolveVtableFunction(
            "26ContainerManagerController",
            off::VTable::ContainerManagerControllerHandlePlaceOne, kMinecraftLibrary);
    }
    if (!s_managerSwapFn) {
        s_managerSwapFn = pl::memory::resolveVtableFunction(
            "26ContainerManagerController",
            off::VTable::ContainerManagerControllerHandleSwap, kMinecraftLibrary);
    }
    if (!s_managerDropFn) {
        s_managerDropFn = pl::memory::resolveVtableFunction(
            "26ContainerManagerController",
            off::VTable::ContainerManagerControllerHandleDrop, kMinecraftLibrary);
    }
}

// Is slot 23 of this manager handleDrop, on a screen the module is already
// driving successfully?
//
// This replaces a guard that demanded the manager's table carry the BASE
// class's own implementation in four neighbouring slots. Two things were wrong
// with that, and the device report showed both:
//
//   * An address comparison across two load units is meaningless. The RTTI
//     lookup returns the address the game's own code calls; the manager's table
//     holds... the same address. Comparing "live" against "resolved" proves
//     nothing and fails for reasons no one can see.
//   * On a stripped library nothing is resolvable at all, and the old guard
//     returned false for every screen. The player's inventory screen then never
//     dropped anything - exactly the report, with the base-class fixture in the
//     tests always passing because the fake resolves itself.
//
// What is actually verifiable is what this module already depends on: the
// screen answered the container map, the inventory grid and armor_items. Every
// one of those calls went through slots 9/11/14/22 of THIS table and returned
// data, so the table is a ContainerManagerController and its layout has not
// moved. Slot 23 is then handleDrop for the same reason 14 is handlePlaceOne -
// the same table, read the same way. On top of that the slot must differ from
// the transfer slots the module already called, because a table with no drop
// transfer there simply repeats one of them.
//
// When the RTTI symbols DO survive, they are still used, as a positive check
// only: a live table that matches a resolved implementation is accepted, and
// one that contradicts it is refused. A missing symbol never turns into a
// refusal any more.
bool managerVtableIsVerified(void* manager) noexcept {
    void* liveDrop =
        readVtableSlot(manager, off::VTable::ContainerManagerControllerHandleDrop);
    if (!liveDrop) return false;

    void* liveGetTakeable = readVtableSlot(
        manager, off::VTable::ContainerManagerControllerGetTakeableItemStackBase);
    void* liveTakeAll =
        readVtableSlot(manager, off::VTable::ContainerManagerControllerHandleTakeAll);
    void* livePlaceOne =
        readVtableSlot(manager, off::VTable::ContainerManagerControllerHandlePlaceOne);
    void* liveSwap =
        readVtableSlot(manager, off::VTable::ContainerManagerControllerHandleSwap);

    // A drop slot that repeats one of the transfers the module already called is
    // not a drop transfer.
    const std::uintptr_t dropAddr = untagAddress(liveDrop);
    for (void* other : {liveGetTakeable, liveTakeAll, livePlaceOne, liveSwap}) {
        if (other && untagAddress(other) == dropAddr) return false;
    }

    // Positive check when the build still carries its symbols: if the live table
    // disagrees with the resolved base implementation anywhere the module reads,
    // the table is not the one the offsets describe.
    if (s_managerPlaceOneFn != 0 && livePlaceOne != nullptr) {
        if (untagAddress(livePlaceOne) != untagAddress(s_managerPlaceOneFn)) return false;
    }
    if (s_managerDropFn != 0 && untagAddress(liveDrop) != untagAddress(s_managerDropFn)) {
        return false;
    }
    return true;
}

void* findNbtNode(void* compound, const char* keyName, std::size_t keyLen, std::uint32_t& outType) noexcept {
    if (!s_nbtTreeFind || !isValidPtr(compound) || !keyName || keyLen == 0) return nullptr;
    auto* base = static_cast<std::byte*>(compound);
    const NbtTreeKey key{keyName, keyLen};
    void* node = s_nbtTreeFind(base + off::ShulkerPreview::CompoundTagTreeRoot, &key);
    if (!isValidPtr(node) || node == base + off::ShulkerPreview::CompoundTagTreeEnd) return nullptr;
    if (!readField(node, off::ShulkerPreview::NbtNodeType, outType)) return nullptr;
    return node;
}

bool readNbtInteger(void* node, std::uint32_t nodeType, int& outValue) noexcept {
    if (!isValidPtr(node)) return false;
    if (nodeType == 1u) { // ByteTag
        std::int8_t v = 0;
        if (!readField(node, off::ShulkerPreview::NbtNodeNumericValue, v)) return false;
        outValue = static_cast<int>(v);
        return true;
    }
    if (nodeType == 2u) { // ShortTag
        std::int16_t v = 0;
        if (!readField(node, off::ShulkerPreview::NbtNodeNumericValue, v)) return false;
        outValue = static_cast<int>(v);
        return true;
    }
    if (nodeType == 3u) { // IntTag
        std::int32_t v = 0;
        if (!readField(node, off::ShulkerPreview::NbtNodeNumericValue, v)) return false;
        outValue = static_cast<int>(v);
        return true;
    }
    return false;
}

std::string normalizeDescriptionId(std::string_view desc) {
    // Converts "item.diamond_helmet.name" or "tile.carved_pumpkin.name" -> "diamond_helmet" / "carved_pumpkin".
    if (desc.size() > 5 && desc.substr(0, 5) == "item.") {
        desc.remove_prefix(5);
    } else if (desc.size() > 5 && desc.substr(0, 5) == "tile.") {
        desc.remove_prefix(5);
    }
    if (desc.size() > 5 && desc.substr(desc.size() - 5) == ".name") {
        desc.remove_suffix(5);
    }
    return std::string(desc);
}

std::string readStackRawName(void* stack, void* item) {
    if (s_getRawNameId) {
        const std::string raw = s_getRawNameId(stack);
        if (!raw.empty() && raw.size() <= 128) return raw;
    }
    if (void* descFn = readVtableSlot(item, off::Inventory::ItemGetDescriptionIdVtableIndex)) {
        const std::string& desc = reinterpret_cast<ItemGetDescriptionIdFn>(descFn)(item);
        if (!desc.empty() && desc.size() <= 128) {
            return normalizeDescriptionId(desc);
        }
    }
    return {};
}

int readStackDamage(void* stack) noexcept {
    if (!isValidPtr(stack)) return 0;
    if (s_nbtTreeFind) {
        void* compound = nullptr;
        if (!readField(stack, off::ShulkerPreview::ItemStackBaseUserData, compound) ||
            !isValidPtr(compound)) {
            return 0;
        }
        std::uint32_t dmgType = 0;
        void* dmgNode = findNbtNode(compound, "Damage", 6, dmgType);
        if (!dmgNode) return 0;
        int dmg = 0;
        if (readNbtInteger(dmgNode, dmgType, dmg)) {
            return std::max(0, dmg);
        }
        return 0;
    }
    if (s_getDamageValue) {
        return std::max(0, static_cast<int>(s_getDamageValue(stack)));
    }
    return 0;
}

void readStackEnchants(void* stack, aa::ArmorEnchants& outEnchants) noexcept {
    if (!s_nbtTreeFind || !isValidPtr(stack)) return;
    void* compound = nullptr;
    if (!readField(stack, off::ShulkerPreview::ItemStackBaseUserData, compound) ||
        !isValidPtr(compound)) {
        return;
    }

    std::uint32_t enchType = 0;
    void* enchNode = findNbtNode(compound, "ench", 4, enchType);
    if (!enchNode || enchType != 9u) return; // Tag::Type::List == 9

    std::uintptr_t vecBegin = 0;
    std::uintptr_t vecEnd = 0;
    if (!readField(enchNode, off::ShulkerPreview::NbtNodeNumericValue, vecBegin) ||
        !readField(enchNode, off::ShulkerPreview::NbtNodeNumericValue + sizeof(void*), vecEnd)) {
        return;
    }
    if (!isValidPtr(reinterpret_cast<const void*>(vecBegin)) || vecEnd < vecBegin) return;
    const std::uintptr_t byteSpan = vecEnd - vecBegin;
    if (byteSpan == 0 || (byteSpan % sizeof(void*)) != 0) return;

    const std::size_t count = std::min(static_cast<std::size_t>(byteSpan / sizeof(void*)), kMaxEnchantEntries);
    for (std::size_t i = 0; i < count; ++i) {
        void* entryCompound = nullptr;
        if (!readValue(reinterpret_cast<const void*>(vecBegin + i * sizeof(void*)), entryCompound) ||
            !isValidPtr(entryCompound)) {
            continue;
        }
        std::uint32_t idType = 0;
        void* idNode = findNbtNode(entryCompound, "id", 2, idType);
        int enchId = -1;
        if (!idNode || !readNbtInteger(idNode, idType, enchId)) continue;

        int enchLvl = 1;
        std::uint32_t lvlType = 0;
        if (void* lvlNode = findNbtNode(entryCompound, "lvl", 3, lvlType)) {
            int parsedLvl = 0;
            if (readNbtInteger(lvlNode, lvlType, parsedLvl) && parsedLvl > 0) {
                enchLvl = parsedLvl;
            }
        }
        outEnchants.applyEnchant(enchId, enchLvl);
    }
}

bool isStackNonEmpty(const void* stack, void*& outItem) noexcept {
    outItem = nullptr;
    if (!isValidPtr(stack)) return false;
    std::uint8_t validFlag = 0;
    std::uint8_t count = 0;
    if (!readField(stack, off::Inventory::ItemStackValid, validFlag) || validFlag == 0) return false;
    if (!readField(stack, off::Inventory::ItemStackCount, count) || count == 0) return false;
    void* counter = nullptr;
    if (!readField(stack, off::Inventory::ItemStackItemCounter, counter) || !isValidPtr(counter)) return false;
    void* item = nullptr;
    if (!readField(counter, off::ShulkerPreview::SharedCounterPointer, item) || !isValidPtr(item)) return false;
    outItem = item;
    return true;
}

aa::ArmorPiece inspectItemStack(const void* constStack) {
    void* stack = const_cast<void*>(constStack);
    void* item = nullptr;
    if (!isStackNonEmpty(stack, item)) return aa::ArmorPiece{};

    const std::string rawName = readStackRawName(stack, item);
    if (rawName.empty()) return aa::ArmorPiece{};

    aa::ArmorPiece piece = aa::classifyArmorItem(rawName);
    if (!piece.valid) return piece;

    if (void* maxDmgFn = readVtableSlot(item, off::VTable::ItemGetMaxDamage)) {
        const int liveMaxDmg = static_cast<int>(reinterpret_cast<ItemGetMaxDamageFn>(maxDmgFn)(item));
        if (liveMaxDmg > 0 && liveMaxDmg <= 10000) {
            piece.maxDurability = liveMaxDmg;
        }
    }

    piece.damage = readStackDamage(stack);
    readStackEnchants(stack, piece.enchants);
    return piece;
}

struct ContainerSlice {
    std::uintptr_t begin = 0;
    std::size_t count = 0;

    void* stack(std::size_t index) const noexcept {
        if (!begin || index >= count) return nullptr;
        return reinterpret_cast<void*>(begin + index * off::Inventory::ItemStackSize);
    }
};

ContainerSlice readFillingContainer(void* container) noexcept {
    ContainerSlice slice{};
    if (!isValidPtr(container)) return slice;
    std::uintptr_t begin = 0;
    std::uintptr_t end = 0;
    if (!readField(container, off::Inventory::FillingContainerItems, begin) ||
        !readField(container, off::Inventory::FillingContainerItems + sizeof(void*), end)) {
        return slice;
    }
    if (!isValidPtr(reinterpret_cast<const void*>(begin)) || end < begin || (begin % alignof(void*)) != 0) {
        return slice;
    }
    const std::uintptr_t span = end - begin;
    if (span == 0 || (span % off::Inventory::ItemStackSize) != 0) return slice;
    const std::size_t count = static_cast<std::size_t>(span / off::Inventory::ItemStackSize);
    if (count == 0 || count > kMaxContainerSlots) return slice;
    slice.begin = begin;
    slice.count = count;
    return slice;
}

void* readPlayerInventoryProxy(void* player) noexcept {
    void* proxy = nullptr;
    if (!readField(player, off::Inventory::PlayerInventory, proxy) || !isValidPtr(proxy)) {
        return nullptr;
    }
    return proxy;
}

ContainerSlice readPlayerInventorySlots(void* player) noexcept {
    void* proxy = readPlayerInventoryProxy(player);
    if (!proxy) return {};
    void* container = nullptr;
    if (!readField(proxy, off::Inventory::PlayerInventoryContainer, container) || !isValidPtr(container)) {
        return {};
    }
    return readFillingContainer(container);
}

void* readPlayerArmorContainer(void* player) noexcept {
    if (!isValidPtr(player)) return nullptr;
    if (s_armorContainerOverride) {
        return s_armorContainerOverride(player);
    }
#ifdef BEDROCKTOOLS_AUTOARMOR_USE_ENTT
    auto* context = reinterpret_cast<EntityContext*>(
        reinterpret_cast<std::uintptr_t>(player) + off::Actor::mEntityContext);
    if (ActorEquipmentComponent* eq = context->tryGetComponent<ActorEquipmentComponent>()) {
        return isValidPtr(eq->armorContainer) ? eq->armorContainer : nullptr;
    }
#endif
    return nullptr;
}

bool readSelectedHotbarSlot(void* player, int& outSlot) noexcept {
    void* proxy = readPlayerInventoryProxy(player);
    if (!proxy) return false;
    std::int32_t selected = -1;
    if (!readField(proxy, off::Inventory::PlayerInventorySelectedSlot, selected)) return false;
    if (selected < 0 || selected >= static_cast<int>(aa::kHotbarSlotCount)) return false;
    outSlot = static_cast<int>(selected);
    return true;
}

bool writeSelectedHotbarSlot(void* player, int slot) noexcept {
    if (slot < 0 || slot >= static_cast<int>(aa::kHotbarSlotCount)) return false;
    void* proxy = readPlayerInventoryProxy(player);
    if (!proxy) return false;
    const std::int32_t value = static_cast<std::int32_t>(slot);
    return writeField(proxy, off::Inventory::PlayerInventorySelectedSlot, value);
}

bool isPlayerUsingItem(void* player) noexcept {
    void* fn = readVtableSlot(player, off::VTable::PlayerGetItemUseDuration);
    if (!fn) return false;
    return reinterpret_cast<PlayerGetItemUseDurationFn>(fn)(player) > 0;
}

bool safeReadBytes(const void* source, void* destination, std::size_t len) noexcept {
    if (len == 0) return true;
    const std::uintptr_t addr = untagAddress(source);
    if (addr < 0x10000ULL) return false;
#if defined(__linux__) || defined(__ANDROID__)
    iovec local{destination, len};
    iovec remote{reinterpret_cast<void*>(addr), len};
    const long n = ::syscall(__NR_process_vm_readv, ::getpid(), &local, 1, &remote, 1, 0L);
    return n == static_cast<long>(len);
#else
    std::memcpy(destination, reinterpret_cast<const void*>(addr), len);
    return true;
#endif
}

bool decodeLibcxxStringAt(const void* strAddr, std::string& out) {
    out.clear();
    std::uint8_t raw[24]{};
    if (!safeReadBytes(strAddr, raw, sizeof(raw))) return false;
    if ((raw[0] & 1u) == 0u) {
        const std::size_t len = static_cast<std::size_t>(raw[0] >> 1);
        if (len == 0 || len > 22) return false;
        for (std::size_t i = 0; i < len; ++i) {
            const unsigned char c = raw[1 + i];
            if (c < 0x20u || c >= 0x7Fu) return false;
        }
        out.assign(reinterpret_cast<const char*>(raw + 1), len);
        return true;
    }
    std::uint64_t len = 0;
    std::uint64_t ptr = 0;
    std::memcpy(&len, raw + 8, sizeof(len));
    std::memcpy(&ptr, raw + 16, sizeof(ptr));
    if (len == 0 || len > 64 || !isValidPtr(reinterpret_cast<const void*>(ptr))) return false;
    std::array<char, 64> buf{};
    if (!safeReadBytes(reinterpret_cast<const void*>(ptr), buf.data(), static_cast<std::size_t>(len))) {
        return false;
    }
    for (std::size_t i = 0; i < len; ++i) {
        const unsigned char c = static_cast<unsigned char>(buf[i]);
        if (c < 0x20u || c >= 0x7Fu) return false;
    }
    out.assign(buf.data(), static_cast<std::size_t>(len));
    return true;
}

struct ManagerCollectionInfo {
    bool inspectedMap = false;
    bool hasArmor = false;
    bool hasCursor = false;
    bool hasCombined = false;
    bool hasHotbar = false;
    bool hasInventory = false;
    // The chest/barrel grid. Present on a storage screen, absent on the player
    // inventory. It is the only place the Clean Up rule may put a piece.
    bool hasContainer = false;
};

// Safely walks ContainerManagerController::mContainers (+0x28, libc++ std::unordered_map)
// to determine the exact UI collections present in this screen without ever invoking
// ContainerManagerController::_transfer on a missing "armor_items" collection (which
// would pass nullptr into ContainerController::getItem on Crafting Table screens).
ManagerCollectionInfo inspectManagerCollections(void* manager) {
    ManagerCollectionInfo info{};
    if (!isValidPtr(manager)) return info;
    const auto* base = static_cast<const std::byte*>(manager);

    std::size_t mapSize = 0;
    void* node = nullptr;
    if (!safeReadProbe(base + off::Inventory::ContainerManagerControllerContainersSize, mapSize) ||
        !safeReadProbe(base + off::Inventory::ContainerManagerControllerContainersFirstNode, node)) {
        return info;
    }
    if (mapSize == 0 || mapSize > kMaxContainerSlots || !isValidPtr(node)) {
        return info;
    }

    std::size_t visited = 0;
    std::string key;
    while (visited < mapSize && isValidPtr(node)) {
        const auto* nodeBytes = static_cast<const std::byte*>(node);
        void* nextNode = nullptr;
        void* controllerPtr = nullptr;
        if (!safeReadProbe(nodeBytes + off::Inventory::ContainerMapNodeNext, nextNode) ||
            !safeReadProbe(nodeBytes + off::Inventory::ContainerMapNodeControllerPtr, controllerPtr) ||
            !decodeLibcxxStringAt(nodeBytes + off::Inventory::ContainerMapNodeKey, key)) {
            return ManagerCollectionInfo{};
        }
        if (isValidPtr(controllerPtr)) {
            if (key == "armor_items") {
                info.hasArmor = true;
            } else if (key == "cursor_items") {
                info.hasCursor = true;
            } else if (key == "combined_hotbar_and_inventory_items") {
                info.hasCombined = true;
            } else if (key == "hotbar_items") {
                info.hasHotbar = true;
            } else if (key == "inventory_items") {
                info.hasInventory = true;
            } else if (key == "container_items") {
                info.hasContainer = true;
            }
        }
        node = nextNode;
        ++visited;
    }

    if (visited == mapSize) {
        info.inspectedMap = true;
    }
    return info;
}

bool validateGameModeObject(void* candidate, void* expectedPlayer, void*& outUseFn) noexcept {
    outUseFn = nullptr;
    if (!isValidPtr(candidate) || !isValidPtr(expectedPlayer)) return false;

    const auto* gmBytes = static_cast<const std::byte*>(candidate);
    void* ownerPlayer = nullptr;
    if (!safeReadProbe(gmBytes + off::GameMode::mPlayer, ownerPlayer)) return false;
    if (untagAddress(ownerPlayer) != untagAddress(expectedPlayer)) return false;

    void** vtable = nullptr;
    if (!safeReadProbe(candidate, vtable) || !isValidPtr(vtable)) return false;
    void* useFn = nullptr;
    if (!safeReadProbe(vtable + off::VTable::GameModeUseItem, useFn) || !isValidPtr(useFn)) return false;

    if (s_gameModeUseItemFn != 0 || s_survivalModeUseItemFn != 0) {
        const std::uintptr_t fnAddr = untagAddress(useFn);
        const bool matchesBase =
            s_gameModeUseItemFn != 0 && fnAddr == untagAddress(s_gameModeUseItemFn);
        const bool matchesSurvival =
            s_survivalModeUseItemFn != 0 && fnAddr == untagAddress(s_survivalModeUseItemFn);
        if (!matchesBase && !matchesSurvival) return false;
    }

    outUseFn = useFn;
    return true;
}

void* resolvePlayerGameMode(void* player, void*& outUseFn) noexcept {
    outUseFn = nullptr;
    if (!isValidPtr(player)) return nullptr;

    std::size_t cachedOffset = 0;
    bool scanDone = false;
    {
        std::lock_guard lock(s_stateMutex);
        if (s_state.trackedPlayer == player) {
            cachedOffset = s_state.gameModeOffset;
            scanDone = s_state.gameModeScanDone;
        }
    }

    const auto* playerBytes = static_cast<const std::byte*>(player);
    auto tryOffset = [&](std::size_t offset) -> void* {
        if (offset == 0) return nullptr;
        void* candidate = nullptr;
        if (!safeReadProbe(playerBytes + offset, candidate)) return nullptr;
        if (!validateGameModeObject(candidate, player, outUseFn)) return nullptr;
        std::lock_guard lock(s_stateMutex);
        if (s_state.trackedPlayer == player) {
            s_state.gameModeOffset = offset;
            s_state.gameModeScanDone = true;
        }
        return candidate;
    };

    if (void* gm = tryOffset(cachedOffset)) return gm;

    static constexpr std::size_t kCandidateOffsets[] = {
        off::Player::mGameMode,
        off::Player::mGameModeLegacy,
        off::Player::mGameModeAlt,
        0xAA0,
    };
    for (const std::size_t offset : kCandidateOffsets) {
        if (offset == cachedOffset) continue;
        if (void* gm = tryOffset(offset)) return gm;
    }

    if (!scanDone) {
        {
            std::lock_guard lock(s_stateMutex);
            if (s_state.trackedPlayer == player) {
                s_state.gameModeScanDone = true;
            }
        }
        // One-shot bounded scan for future minor Bedrock patches shifting Player::mGameMode.
        for (std::size_t offset = 0x960; offset < 0xB60; offset += sizeof(void*)) {
            if (void* gm = tryOffset(offset)) return gm;
        }
    }

    return nullptr;
}

bool invokeGameModeUseItem(void* player, void* itemStack) noexcept {
    if (!isValidPtr(player) || !isValidPtr(itemStack)) return false;
    void* useFn = nullptr;
    void* gameMode = resolvePlayerGameMode(player, useFn);
    if (!gameMode || !useFn) return false;
    return reinterpret_cast<GameModeUseItemFn>(useFn)(gameMode, itemStack, kHandSlotMainhand);
}

bool parseBoolString(std::string_view value) noexcept {
    return value == "true" || value == "1" || value == "True" || value == "TRUE";
}

bool parseIntString(std::string_view value, int& outValue) noexcept {
    if (value.empty()) return false;
    std::string copy(value);
    char* end = nullptr;
    const long parsed = std::strtol(copy.c_str(), &end, 10);
    if (end == copy.c_str() || *end != '\0') return false;
    outValue = static_cast<int>(parsed);
    return true;
}

// Container screen tick detours (run directly on the UI thread owning the controller).
std::uint32_t containerScreenTickDetour(void* self) {
    const std::uint32_t res = s_containerTickOrig ? s_containerTickOrig(self) : 0u;
    if (!s_inContainerTick) {
        s_inContainerTick = true;
        if (AutoArmorModule* mod = g_autoArmorMod) {
            mod->onContainerTick(self);
        }
        s_inContainerTick = false;
    }
    return res;
}

std::uint32_t craftingScreenTickDetour(void* self) {
    const std::uint32_t res = s_craftingTickOrig ? s_craftingTickOrig(self) : 0u;
    if (!s_inContainerTick) {
        s_inContainerTick = true;
        if (AutoArmorModule* mod = g_autoArmorMod) {
            mod->onContainerTick(self);
        }
        s_inContainerTick = false;
    }
    return res;
}

void containerManagerCloseDetour(void* manager) {
    if (AutoArmorModule* mod = g_autoArmorMod) {
        mod->onContainerLeave(manager);
    }
    if (s_containerCloseOrig) {
        s_containerCloseOrig(manager);
    }
}

} // namespace

AutoArmorModule::AutoArmorModule()
    : Module("Auto Armor", "Automatically equips and upgrades the best armor from your hotbar and inventory.") {
    hideInHudEditor = true;
    g_autoArmorMod = this;
}

AutoArmorModule::~AutoArmorModule() {
    // Drop the on-screen keycap before the instance goes away: the launcher
    // holds a copy of the click callback until the button is unregistered.
    pl::modmenu::unregisterButton("autoarmor_toggle");
    if (g_autoArmorMod == this) g_autoArmorMod = nullptr;
}

void AutoArmorModule::onInit() {
    if (m_initialized.exchange(true, std::memory_order_acq_rel)) return;
    ensureSignaturesResolved();
    installNativeHooks();

    auto& bus = bedrocktools::events::bus();
    bus.subscribe<bedrocktools::events::LocalPlayerTickEvent>(
        [](bedrocktools::events::LocalPlayerTickEvent& event) {
            if (AutoArmorModule* mod = g_autoArmorMod) {
                mod->onLocalPlayerTick(event.player);
            }
        });
    bus.subscribe<bedrocktools::events::ScreenStateEvent>(
        [](bedrocktools::events::ScreenStateEvent& event) {
            if (AutoArmorModule* mod = g_autoArmorMod) {
                mod->onScreenState(
                    event.screen == bedrocktools::events::ScreenKind::Container,
                    event.phase == bedrocktools::events::ScreenPhase::Opened,
                    event.controller);
            }
        });
}

void AutoArmorModule::installNativeHooks() {
    if (!s_containerTickHook) {
        const std::uintptr_t baseTick = pl::memory::resolveVtableFunction(
            "25ContainerScreenController",
            off::VTable::ContainerScreenControllerTick,
            kMinecraftLibrary);
        if (baseTick) {
            s_containerTickHook = bedrocktools::hooks::install(
                reinterpret_cast<void*>(baseTick),
                reinterpret_cast<void*>(containerScreenTickDetour),
                reinterpret_cast<void**>(&s_containerTickOrig));
        }

        const std::uintptr_t craftTick = pl::memory::resolveVtableFunction(
            "24CraftingScreenController",
            off::VTable::ContainerScreenControllerTick,
            kMinecraftLibrary);
        if (craftTick && craftTick != baseTick) {
            s_craftingTickHook = bedrocktools::hooks::install(
                reinterpret_cast<void*>(craftTick),
                reinterpret_cast<void*>(craftingScreenTickDetour),
                reinterpret_cast<void**>(&s_craftingTickOrig));
        }
    }

    if (!s_containerCloseHook) {
        // ContainerScreenController::onLeave (vtable[16], 0x9DD1158) is a 16-byte leaf
        // tail-call directly into ContainerManagerController::closeContainers (vtable[28],
        // 0x10135B74, >160 bytes). Hook closeContainers for a clean, roomy ARM64 prologue.
        const std::uintptr_t closeContainers = pl::memory::resolveVtableFunction(
            "26ContainerManagerController",
            off::VTable::ContainerManagerControllerCloseContainers,
            kMinecraftLibrary);
        if (closeContainers) {
            s_containerCloseHook = bedrocktools::hooks::install(
                reinterpret_cast<void*>(closeContainers),
                reinterpret_cast<void*>(containerManagerCloseDetour),
                reinterpret_cast<void**>(&s_containerCloseOrig));
        }
    }
}

void AutoArmorModule::resetRuntimeState() {
    std::lock_guard lock(s_stateMutex);
    s_state.hotbarSm.reset();
    s_state.cooldown.reset();
    s_state.rejectedManager = nullptr;
    s_state.containerBaseline.reset();
}

namespace {

// Built once: the launcher caches a rasterized icon per definition, so handing
// it byte-identical SVGs keeps a re-register free.
const std::string& armorKeycap(bool active) {
    static const std::string idle = overlaytoggle::keycapIcon(overlaytoggle::armorGlyph, false);
    static const std::string on = overlaytoggle::keycapIcon(overlaytoggle::armorGlyph, true);
    return active ? on : idle;
}

} // namespace

void AutoArmorModule::syncScreenButton() {
    // The keycap shows `enabled`, the state that actually decides whether
    // armor is being equipped -- not masterEnabled. The two only differ while
    // a keybind has the module suspended, and in that case "off" is the truth.
    const bool wanted = showScreenButton;
    const int state = wanted ? (enabled ? 1 : 0) : -1;
    if (m_buttonAppliedState.exchange(state, std::memory_order_relaxed) == state) return;

    const auto plan = overlaytoggle::planButton(wanted, enabled,
                                                armorKeycap(false), armorKeycap(true),
                                                0.90f, 0.95f);
    const bool registered = overlaytoggle::applyButton(
        "autoarmor_toggle", moduleId, "Auto Armor", "Armor", plan, [] {
            if (!g_autoArmorMod) return;
            g_autoArmorMod->setMasterEnabled(!g_autoArmorMod->masterEnabled);
            // setMasterEnabled only runs onEnable/onDisable when the effective
            // state actually moved; sync unconditionally so the keycap is
            // right even when a keybind is holding the module down.
            g_autoArmorMod->syncScreenButton();
        });
    m_buttonRegistered.store(registered, std::memory_order_relaxed);
}

bool AutoArmorModule::screenButtonRegistered() const noexcept {
    return m_buttonRegistered.load(std::memory_order_relaxed);
}

void AutoArmorModule::onMenuRegistered() {
    syncScreenButton();
}

void AutoArmorModule::onEnable() {
    ensureSignaturesResolved();
    installNativeHooks();
    resetRuntimeState();
    syncScreenButton();
}

void AutoArmorModule::onDisable() {
    resetRuntimeState();
    syncScreenButton();
}

aa::Config AutoArmorModule::snapshotConfig() const {
    std::lock_guard lock(m_configMutex);
    aa::Config cfg{};
    cfg.mode = static_cast<aa::OperatingMode>(std::clamp(mode, 0, 2));
    cfg.equipDelayMs = aa::clampEquipDelayMs(equipDelayMs);
    cfg.minDurabilityPercent = aa::clampMinDurabilityPercent(minDurabilityPercent);
    cfg.enchantPriority = static_cast<aa::EnchantPriority>(std::clamp(enchantPriority, 0, 4));
    cfg.keepElytra = keepElytra;
    cfg.keepCarvedPumpkin = keepCarvedPumpkin;
    cfg.avoidCurseOfBinding = avoidCurseOfBinding;
    cfg.restoreHotbarSlot = restoreHotbarSlot;
    cfg.equipWhileUsingItem = equipWhileUsingItem;
    cfg.preferThorns = preferThorns;
    cfg.cleanUpArmor = cleanUpArmor;
    cfg.dropArmorOnGround = dropArmorOnGround;
    cfg.disposalScope = static_cast<aa::DisposalScope>(std::clamp(disposalScope, 0, 2));
    cfg.keepEnchantedArmor = keepEnchantedArmor;
    cfg.keepAnyEnchanted = keepAnyEnchanted;
    return cfg;
}

void AutoArmorModule::onScreenState(bool isContainer, bool opened, void* controller) {
    std::lock_guard lock(s_stateMutex);
    if (isContainer) {
        if (opened) {
            if (!controller || controller != s_state.activeScreenController) {
                ++s_state.containerDepth;
            } else if (s_state.containerDepth == 0) {
                s_state.containerDepth = 1;
            }
            s_state.activeScreenController = controller;
            s_state.rejectedManager = nullptr;
            s_state.cooldown.clearSlotBackoffs();
        } else {
            if (s_state.containerDepth > 0) --s_state.containerDepth;
            if (s_state.containerDepth == 0 ||
                (controller && controller == s_state.activeScreenController)) {
                s_state.containerDepth = 0;
                s_state.sawContainerTick = false;
                s_state.activeScreenController = nullptr;
                s_state.activeManager = nullptr;
                s_state.rejectedManager = nullptr;
            }
        }
    } else {
        // Use boolean semantics for chat so duplicate ChatScreen::onOpen calls
        // on a cached ChatScreenController cannot wedge chatDepth >= 2.
        s_state.chatDepth = opened ? 1 : 0;
    }
}

void AutoArmorModule::onContainerLeave(void* controllerOrManager) {
    std::lock_guard lock(s_stateMutex);
    if (!controllerOrManager ||
        controllerOrManager == s_state.activeScreenController ||
        controllerOrManager == s_state.activeManager) {
        s_state.sawContainerTick = false;
        s_state.activeScreenController = nullptr;
        s_state.activeManager = nullptr;
        s_state.rejectedManager = nullptr;
        s_state.containerDepth = 0;
        // The next screen is a new visit, with its own idea of what the
        // player already had.
        s_state.containerBaseline.reset();
    } else if (s_state.containerDepth > 0) {
        --s_state.containerDepth;
    }
}

bool AutoArmorModule::isContainerOpen() const noexcept {
    std::lock_guard lock(s_stateMutex);
    if (s_state.sawContainerTick) {
        const std::uint64_t nowMs = steadyNowMs();
        if (nowMs >= s_state.lastContainerTickMs &&
            (nowMs - s_state.lastContainerTickMs) < kContainerTickStaleMs) {
            return true;
        }
        // ContainerScreenController::tick() runs every frame while open; once it
        // stops ticking past kContainerTickStaleMs, auto-recover from any missed close.
        s_state.sawContainerTick = false;
        s_state.containerDepth = 0;
        s_state.activeScreenController = nullptr;
        s_state.activeManager = nullptr;
        return false;
    }
    return s_state.containerDepth > 0;
}

bool AutoArmorModule::isChatOpen() const noexcept {
    std::lock_guard lock(s_stateMutex);
    return s_state.chatDepth > 0;
}

std::uint64_t AutoArmorModule::equipCount() const noexcept {
    return m_equipCount.load(std::memory_order_acquire);
}

std::uint64_t AutoArmorModule::disposeCount() const noexcept {
    return m_disposeCount.load(std::memory_order_acquire);
}

void AutoArmorModule::onLocalPlayerTick(void* localPlayer) {
    if (!enabled || !isValidPtr(localPlayer) || isActorRemoved(localPlayer)) return;
    ensureSignaturesResolved();

    const aa::Config cfg = snapshotConfig();
    const std::uint64_t nowMs = steadyNowMs();

    // Detect player/world change and reset transient state safely.
    {
        std::lock_guard lock(s_stateMutex);
        if (s_state.trackedPlayer != localPlayer) {
            s_state.trackedPlayer = localPlayer;
            s_state.gameModeOffset = 0;
            s_state.gameModeScanDone = false;
            s_state.hotbarSm.reset();
            s_state.cooldown.reset();
            s_state.containerDepth = 0;
            s_state.chatDepth = 0;
            s_state.sawContainerTick = false;
            s_state.activeScreenController = nullptr;
            s_state.activeManager = nullptr;
            s_state.rejectedManager = nullptr;
        }
    }

    // Hotbar auto-equip runs only in Smart or HotbarOnly mode while no screen/chat is open.
    const bool screenBlocked = isContainerOpen() || isChatOpen();
    const bool usingItemBlocked = !cfg.equipWhileUsingItem && isPlayerUsingItem(localPlayer);

    if (cfg.mode == aa::OperatingMode::InventoryOnly || screenBlocked || usingItemBlocked) {
        int curSlot = -1;
        if (readSelectedHotbarSlot(localPlayer, curSlot)) {
            aa::HotbarStep abortStep{};
            {
                std::lock_guard lock(s_stateMutex);
                if (s_state.hotbarSm.isPending()) {
                    abortStep = s_state.hotbarSm.abortAndRestore(curSlot, cfg.restoreHotbarSlot);
                }
            }
            if (abortStep.kind == aa::HotbarStepKind::RestoreSlotOnly) {
                writeSelectedHotbarSlot(localPlayer, abortStep.slotToRestore);
            }
        }
        return;
    }

    // Validate Player::mGameMode BEFORE switching hotbar slots so we never
    // flicker the hotbar or dereference a stale/unvalidated pointer on Tick 2.
    void* validatedUseFn = nullptr;
    if (!resolvePlayerGameMode(localPlayer, validatedUseFn)) {
        int curSlot = -1;
        if (readSelectedHotbarSlot(localPlayer, curSlot)) {
            aa::HotbarStep abortStep{};
            {
                std::lock_guard lock(s_stateMutex);
                if (s_state.hotbarSm.isPending()) {
                    abortStep = s_state.hotbarSm.abortAndRestore(curSlot, cfg.restoreHotbarSlot);
                }
            }
            if (abortStep.kind == aa::HotbarStepKind::RestoreSlotOnly) {
                writeSelectedHotbarSlot(localPlayer, abortStep.slotToRestore);
            }
        }
        return;
    }

    int currentSlot = -1;
    if (!readSelectedHotbarSlot(localPlayer, currentSlot)) return;

    const ContainerSlice invSlots = readPlayerInventorySlots(localPlayer);
    if (invSlots.count < aa::kHotbarSlotCount) return;

    void* armorContainer = readPlayerArmorContainer(localPlayer);
    if (!isValidPtr(armorContainer)) return;
    const ContainerSlice armorSlots = readFillingContainer(armorContainer);
    if (armorSlots.count < aa::kArmorSlotCount) return;

    std::array<aa::ArmorPiece, aa::kArmorSlotCount> equipped{};
    for (std::size_t i = 0; i < aa::kArmorSlotCount; ++i) {
        equipped[i] = inspectItemStack(armorSlots.stack(i));
    }

    std::array<aa::ArmorPiece, aa::kTotalInventorySlots> hotbar{};
    for (std::size_t i = 0; i < aa::kHotbarSlotCount; ++i) {
        hotbar[i] = inspectItemStack(invSlots.stack(i));
    }

    aa::HotbarStep step{};
    {
        std::lock_guard lock(s_stateMutex);
        if (s_state.hotbarSm.isPending()) {
            // Complete the second tick of the 2-tick hotbar equip sequence.
            step = s_state.hotbarSm.step(currentSlot, hotbar, aa::EquipAction{}, cfg.restoreHotbarSlot);
        } else {
            if (!s_state.cooldown.canAct(nowMs, cfg.equipDelayMs)) return;
            const auto blocked = s_state.cooldown.blockedMask(nowMs);
            const aa::EquipAction action = aa::selectBestAction(
                equipped, hotbar, aa::kHotbarSlotCount, cfg, blocked);
            if (!action.valid) return;
            step = s_state.hotbarSm.step(currentSlot, hotbar, action, cfg.restoreHotbarSlot);
        }
    }

    if (step.kind == aa::HotbarStepKind::SelectSlot) {
        // Tick N: switch mSelected so LocalPlayer::normalTick naturally sends MobEquipmentPacket.
        writeSelectedHotbarSlot(localPlayer, step.slotToSelect);
        return;
    }

    if (step.kind == aa::HotbarStepKind::RestoreSlotOnly) {
        writeSelectedHotbarSlot(localPlayer, step.slotToRestore);
        return;
    }

    if (step.kind == aa::HotbarStepKind::UseItemNow) {
        void* stackPtr = invSlots.stack(static_cast<std::size_t>(step.slotToUse));
        const bool ok = invokeGameModeUseItem(localPlayer, stackPtr);
        if (step.slotToRestore >= 0) {
            writeSelectedHotbarSlot(localPlayer, step.slotToRestore);
        }

        std::lock_guard lock(s_stateMutex);
        s_state.cooldown.recordAction(nowMs);
        if (ok) {
            m_equipCount.fetch_add(1, std::memory_order_relaxed);
        } else {
            s_state.cooldown.recordSlotFailure(step.targetArmorSlot, nowMs);
        }
    }
}

namespace {

// The collection name and index a 0..35 inventory slot has on this screen.
BedrockSlotData inventorySlotData(bool useCombined, int inventorySlot) noexcept {
    static constexpr std::string_view kHotbarCollection = "hotbar_items";
    static constexpr std::string_view kInventoryCollection = "inventory_items";
    static constexpr std::string_view kCombinedCollection = "combined_hotbar_and_inventory_items";

    if (useCombined) return BedrockSlotData{kCombinedCollection, inventorySlot};
    if (inventorySlot < static_cast<int>(aa::kHotbarSlotCount)) {
        return BedrockSlotData{kHotbarCollection, inventorySlot};
    }
    return BedrockSlotData{kInventoryCollection,
                           inventorySlot - static_cast<int>(aa::kHotbarSlotCount)};
}

// The bookkeeping both disposal targets share once the transfer returned.
bool recordDisposal(void* manager,
                    const aa::DisposalAction& action,
                    std::uint64_t nowMs,
                    bool ok) noexcept {
    {
        std::lock_guard lock(s_stateMutex);
        s_state.cooldown.recordAction(nowMs);
    }
    if (!ok) return false;

    // Count the piece as something the player already had, so if Chest Stealer
    // picks it straight back up it is out of scope and is not handed over a
    // second time. Without this the two modules would pass it back and forth
    // for as long as the screen is open -- and the ledger below cannot stop
    // that on its own, because Chest Stealer ships as its own .so and reads a
    // different copy of these globals.
    //
    // A dropped piece is still counted: the ground is not a container, but the
    // rule must not try to dispose of it again before the next tick notices it
    // is gone.
    {
        std::lock_guard lock(s_stateMutex);
        if (s_state.containerBaseline.manager == manager) {
            s_state.containerBaseline.add(action.expectedRawNameId, action.expectedDamage);
        }
    }

    // Still recorded: inside a build where both modules live in the same
    // library this is what stops Chest Stealer wanting the piece again.
    bedrocktools::sdk::armorledger::recordDisposed(action.expectedRawNameId,
                                                   action.expectedDamage);
    return true;
}

// What one inventory scan saw.
struct InventoryScan {
    // The screen answered with a stack object for at least one player slot.
    // That is not the same as "the inventory is not empty": the game hands back
    // one shared empty stack for every empty slot and every missing slot alike,
    // so only one of these says anything at all.
    bool answered = false;
    // The Pocket UI collection is in use, so slot indices map 1:1.
    bool useCombined = false;
};

// Reads the player's 36 inventory slots the way the open screen lays them out.
//
// Pocket UI answers every slot from one combined collection; Classic UI splits
// them into a hotbar grid and a main grid behind a 9-slot hotbar. Both are
// probed here so the two disposal paths can share one scan. Returns false when
// the screen answers with no stack object at all, which is not the same thing
// as an empty inventory (the caller settles that separately).
template <typename GetTakeableFn>
InventoryScan scanInventoryGrid(void* manager,
                                const ManagerCollectionInfo& collections,
                                GetTakeableFn getTakeable,
                                const void* missingSentinel,
                                std::array<aa::ArmorPiece, aa::kTotalInventorySlots>& inventory) {
    InventoryScan scan{};
    static constexpr std::string_view kHotbarCollection = "hotbar_items";
    static constexpr std::string_view kInventoryCollection = "inventory_items";
    static constexpr std::string_view kCombinedCollection = "combined_hotbar_and_inventory_items";

    if (collections.hasCombined) {
        for (std::size_t rawSlot = 0; rawSlot < aa::kTotalInventorySlots; ++rawSlot) {
            const void* stack = getTakeable(
                manager, BedrockSlotData{kCombinedCollection, static_cast<int>(rawSlot)});
            if (isValidPtr(stack) && stack != missingSentinel) {
                scan.answered = true;
                scan.useCombined = true;
                inventory[rawSlot] = inspectItemStack(stack);
            }
        }
    }
    if (!scan.useCombined) {
        if (collections.hasHotbar) {
            for (std::size_t rawSlot = 0; rawSlot < aa::kHotbarSlotCount; ++rawSlot) {
                const void* stack = getTakeable(
                    manager, BedrockSlotData{kHotbarCollection, static_cast<int>(rawSlot)});
                if (isValidPtr(stack) && stack != missingSentinel) {
                    scan.answered = true;
                    inventory[rawSlot] = inspectItemStack(stack);
                }
            }
        }
        if (collections.hasInventory) {
            const std::size_t mainCount = aa::kTotalInventorySlots - aa::kHotbarSlotCount;
            for (std::size_t invIdx = 0; invIdx < mainCount; ++invIdx) {
                const void* stack = getTakeable(
                    manager, BedrockSlotData{kInventoryCollection, static_cast<int>(invIdx)});
                if (isValidPtr(stack) && stack != missingSentinel) {
                    scan.answered = true;
                    inventory[aa::kHotbarSlotCount + invIdx] = inspectItemStack(stack);
                }
            }
        }
    }
    return scan;
}

// Throws one whole stack on the ground through the game's own drop transfer.
//
// This is meant to be indistinguishable from the player dragging the piece out
// of the inventory window: the transfer is the same ItemStackRequest the drop
// gesture produces, so the server validates it exactly as it validates a
// manual drop. Nothing is written into slot memory.
//
// It is the one call in this module that no signature covers, so it is guarded
// twice: the manager's vtable has to still match the ContainerManagerController
// implementations this SDK's slot numbers were derived from, and the slot has
// to be one the caller just read a stack out of. Otherwise it returns false and
// the piece stays where it is.
bool dropInventoryStack(void* manager, const BedrockSlotData& srcSlot) noexcept {
    if (!isValidPtr(manager)) return false;
    if (!managerVtableIsVerified(manager)) return false;

    void* dropRaw =
        readVtableSlot(manager, off::VTable::ContainerManagerControllerHandleDrop);
    if (!dropRaw) return false;
    // A vtable slot shared with one of the implementations already known to be
    // correct means the table is not the one it should be.
    const std::uintptr_t dropAddr = untagAddress(dropRaw);
    for (const std::uintptr_t known : {s_managerGetTakeableFn, s_managerTakeAllFn,
                                       s_managerPlaceOneFn, s_managerSwapFn}) {
        if (known != 0 && dropAddr == untagAddress(known)) return false;
    }

    ItemTransferAmountBox amount{};
    amount.value = 1;  // RequestAmount: 1 means the whole stack
    amount.tag = kTransferTagRequestAmount;
    amount.hasLimit = 0;

    auto handleDrop = reinterpret_cast<ContainerManagerHandleDropFn>(dropRaw);
    return handleDrop(manager, srcSlot, amount);
}

} // namespace

namespace {

// Hands one clearly-beaten armor piece back to the open container.
//
// This runs on a storage screen, where "armor_items" does not exist, so the
// worn set is read from the player instead of from the screen. Nothing new is
// called into the game: the transfer uses the same handlePlaceOne/handleTakeAll
// the equip path already uses, with "container_items" as the destination.
//
// Every collection touched is confirmed present in the manager's map first,
// for the same reason the equip path does it: _transfer on a collection this
// screen does not have would hand nullptr to ContainerController::getItem.
bool runCleanUpOnContainerScreen(
    void* manager,
    const ManagerCollectionInfo& collections,
    const aa::Config& cfg,
    std::uint64_t nowMs) {
    if (!cfg.cleanUpArmor) return false;
    if (!collections.inspectedMap || !collections.hasContainer) return false;

    void* getTakeableRaw =
        readVtableSlot(manager, off::VTable::ContainerManagerControllerGetTakeableItemStackBase);
    void* handlePlaceOneRaw =
        readVtableSlot(manager, off::VTable::ContainerManagerControllerHandlePlaceOne);
    void* handleTakeAllRaw =
        readVtableSlot(manager, off::VTable::ContainerManagerControllerHandleTakeAll);
    if (!getTakeableRaw || !handlePlaceOneRaw) return false;

    auto getTakeable = reinterpret_cast<ContainerManagerGetTakeableFn>(getTakeableRaw);
    auto handlePlaceOne = reinterpret_cast<ContainerManagerHandlePlaceOneFn>(handlePlaceOneRaw);
    auto handleTakeAll = handleTakeAllRaw
        ? reinterpret_cast<ContainerManagerHandleTakeAllFn>(handleTakeAllRaw)
        : nullptr;

    static constexpr std::string_view kMissingCollection = "__aa_missing__";
    static constexpr std::string_view kCursorCollection = "cursor_items";
    static constexpr std::string_view kContainerCollection = "container_items";

    const void* missingSentinel = getTakeable(manager, BedrockSlotData{kMissingCollection, 0});

    // Never act while the player is dragging something on the cursor.
    if (collections.hasCursor) {
        const void* cursorStack = getTakeable(manager, BedrockSlotData{kCursorCollection, 0});
        void* cursorItem = nullptr;
        if (isValidPtr(cursorStack) && cursorStack != missingSentinel &&
            isStackNonEmpty(cursorStack, cursorItem)) {
            return false;
        }
    }

    // The armor the player is wearing, read from the player: this screen has
    // no armor_items collection to read it from.
    void* trackedPlayer = nullptr;
    {
        std::lock_guard lock(s_stateMutex);
        trackedPlayer = s_state.trackedPlayer;
    }
    if (!isValidPtr(trackedPlayer) || isActorRemoved(trackedPlayer)) return false;
    void* armorContainer = readPlayerArmorContainer(trackedPlayer);
    if (!isValidPtr(armorContainer)) return false;
    const ContainerSlice armorSlots = readFillingContainer(armorContainer);
    // Without a readable worn set there is nothing to compare against, and a
    // comparison that cannot be made must never end in giving an item away.
    if (armorSlots.count < aa::kArmorSlotCount) return false;

    std::array<aa::ArmorPiece, aa::kArmorSlotCount> equipped{};
    for (std::size_t i = 0; i < aa::kArmorSlotCount; ++i) {
        equipped[i] = inspectItemStack(armorSlots.stack(i));
    }

    // The player's 36 slots as this screen lays them out.
    std::array<aa::ArmorPiece, aa::kTotalInventorySlots> inventory{};
    const InventoryScan scan =
        scanInventoryGrid(manager, collections, getTakeable, missingSentinel, inventory);
    const bool useCombined = scan.useCombined;

    // A probe that found no stack object anywhere is ambiguous: the game hands
    // back one shared empty ItemStack both for a slot that holds nothing and
    // for a slot that does not exist, so "the player carries nothing" and
    // "this screen does not lay out the player's slots" read the same. The
    // container grid settles it. If a slot over there answers with a stack
    // object of its own then the probe works and the player really is
    // empty-handed - someone who opened a chest with nothing on them, which is
    // a baseline of zero and the very visit where looted armor shows up.
    if (!scan.answered) {
        bool probeWorks = false;
        for (int slot = 0; slot < static_cast<int>(kMaxContainerSlots); ++slot) {
            const void* stack = getTakeable(manager, BedrockSlotData{kContainerCollection, slot});
            if (isValidPtr(stack) && stack != missingSentinel) {
                probeWorks = true;
                break;
            }
        }
        if (!probeWorks) return false;
    }

    // The first tick of a visit only records what the player already had, so
    // nothing that was in the inventory before the screen opened is ever in
    // scope. Taking it here rather than on the screen-state event costs at
    // most one tick of lateness, and a late baseline only ever counts loot as
    // the player's own - it keeps a piece, it never gives one away.
    bool freshBaseline = false;
    {
        std::lock_guard lock(s_stateMutex);
        if (s_state.containerBaseline.manager != manager) {
            s_state.containerBaseline.reset();
            s_state.containerBaseline.manager = manager;
            for (const aa::ArmorPiece& piece : inventory) {
                if (piece.valid && !piece.rawNameId.empty()) {
                    s_state.containerBaseline.add(piece.rawNameId, piece.damage);
                }
            }
            freshBaseline = true;
        }
    }
    // Nothing has arrived yet by definition on the first tick of a visit - but
    // All Spare Armor does not care what arrived: its scope is everything that
    // is not worn, so it starts working on that same tick.
    if (freshBaseline && cfg.disposalScope != aa::DisposalScope::AllSpare) return false;

    // Which of those pieces the rule is allowed to touch: the ones the player
    // did not already have when the screen opened. Counting occurrences in
    // slot order means the copies the player brought stay theirs and only the
    // surplus is in scope.
    //
    // The ledger is consulted as well, for the piece an upgrade took off
    // before this screen was ever opened; that one is recorded by this module
    // itself, so it is in this library's copy of the ledger.
    std::array<bool, aa::kTotalInventorySlots> inScope{};
    {
        std::lock_guard lock(s_stateMutex);
        const InventoryBaseline& baseline = s_state.containerBaseline;
        InventoryBaseline seen{};
        for (std::size_t i = 0; i < aa::kTotalInventorySlots; ++i) {
            const aa::ArmorPiece& piece = inventory[i];
            if (!piece.valid || piece.rawNameId.empty()) continue;
            seen.add(piece.rawNameId, piece.damage);
            const bool arrivedThisVisit =
                seen.countOf(piece.rawNameId, piece.damage) >
                baseline.countOf(piece.rawNameId, piece.damage);
            inScope[i] = arrivedThisVisit ||
                         bedrocktools::sdk::armorledger::arrivedThisSession(piece.rawNameId,
                                                                           piece.damage);
        }
    }

    const aa::DisposalAction action =
        aa::selectDisposalAction(equipped, inventory, inScope, aa::kTotalInventorySlots, cfg);
    if (!action.valid) return false;

    // The source slot, in the collection names this screen actually uses.
    const BedrockSlotData srcSlot = [&]() -> BedrockSlotData {
        return inventorySlotData(useCombined, action.sourceInventorySlot);
    }();

    // A free slot in the container to put it in. Clean Up's only destination is
    // the container: the ground drop is a separate feature with its own switch,
    // not a place this rule can send a piece to. Placing onto an occupied slot
    // would either stack or swap; neither is wanted here.
    //
    // An empty slot and a slot that does not exist can be indistinguishable:
    // the game hands back one shared empty ItemStack both for "this slot holds
    // nothing" and for "no such slot", which is why the probe above can detect
    // a missing collection at all. Placing into a slot that does not exist
    // would hand nullptr to ContainerController::getItem, so a slot is only
    // used once it is proven to be inside the grid:
    //   * a slot answering with a stack object of its own is real;
    //   * slot 0 is real whenever the collection itself is present, which the
    //     manager's map already confirmed;
    //   * any slot before one that holds an item is real, because a container
    //     grid is contiguous.
    // Anything still unproven is treated as a full container, which keeps the
    // piece instead of risking it.
    int freeContainerSlot = -1;
    int unprovenEmptySlot = -1;
    int lastOccupiedSlot = -1;
    for (int slot = 0; slot < static_cast<int>(kMaxContainerSlots); ++slot) {
        const void* stack = getTakeable(manager, BedrockSlotData{kContainerCollection, slot});
        const bool ownStackObject = isValidPtr(stack) && stack != missingSentinel;
        void* item = nullptr;
        if (ownStackObject && isStackNonEmpty(stack, item)) {
            lastOccupiedSlot = slot;
            continue;
        }
        if (ownStackObject) {
            freeContainerSlot = slot; // a real slot that is empty
            break;
        }
        if (unprovenEmptySlot < 0) unprovenEmptySlot = slot;
        if (unprovenEmptySlot == 0) break; // slot 0 exists; no need to scan on
    }
    if (freeContainerSlot < 0 && unprovenEmptySlot >= 0 &&
        (unprovenEmptySlot == 0 || unprovenEmptySlot < lastOccupiedSlot)) {
        freeContainerSlot = unprovenEmptySlot;
    }
    if (freeContainerSlot < 0) return false; // the container is full: keep the piece

    const BedrockSlotData dstSlot{kContainerCollection, freeContainerSlot};

    bool ok = handlePlaceOne(manager, srcSlot, dstSlot);
    if (!ok && handleTakeAll) {
        ok = handleTakeAll(manager, dstSlot, srcSlot);
    }
    return recordDisposal(manager, action, nowMs, ok);
}

// The player's own inventory holds the armor collection, so it is not a
// storage screen and nothing can be handed to it. It is, however, where the
// player picks a piece up and drops it by hand - the gesture this rule copies.
//
// There is no baseline here on purpose: the inventory screen is not a container
// visit, and what the player carries is exactly what they chose to carry. Only
// All Spare Armor acts here, because it is the one scope whose answer does not
// depend on where a piece came from.
bool runDisposalOnOwnInventory(
    void* manager,
    const ManagerCollectionInfo& collections,
    const aa::Config& cfg,
    std::uint64_t nowMs,
    DropGate& gate,
    int& gateSlots,
    int& gateArmor) {
    if (!cfg.dropArmorOnGround) { gate = DropGate::FeatureOff; return false; }
    if (!collections.inspectedMap) { gate = DropGate::MapUnreadable; return false; }
    if (!collections.hasArmor) { gate = DropGate::OnlyWornPieces; return false; }

    void* getTakeableRaw = readVtableSlot(
        manager, off::VTable::ContainerManagerControllerGetTakeableItemStackBase);
    if (!getTakeableRaw) { gate = DropGate::MapUnreadable; return false; }
    auto getTakeable = reinterpret_cast<ContainerManagerGetTakeableFn>(getTakeableRaw);

    static constexpr std::string_view kMissingCollection = "__aa_missing__";
    static constexpr std::string_view kCursorCollection = "cursor_items";
    const void* missingSentinel = getTakeable(manager, BedrockSlotData{kMissingCollection, 0});

    // Never act while something is held on the cursor.
    if (!collections.hasCursor) { gate = DropGate::NoCursorCollection; return false; }
    const void* cursorStack = getTakeable(manager, BedrockSlotData{kCursorCollection, 0});
    void* cursorItem = nullptr;
    if (isValidPtr(cursorStack) && cursorStack != missingSentinel &&
        isStackNonEmpty(cursorStack, cursorItem)) {
        gate = DropGate::CursorOccupied;
        return false;
    }

    void* trackedPlayer = nullptr;
    {
        std::lock_guard lock(s_stateMutex);
        trackedPlayer = s_state.trackedPlayer;
    }
    if (!isValidPtr(trackedPlayer) || isActorRemoved(trackedPlayer)) {
        gate = DropGate::NoTrackedPlayer;
        return false;
    }

    // The worn set, read from the screen where it is available so the pieces
    // that are actually worn here are the ones this manager shows.
    std::array<aa::ArmorPiece, aa::kArmorSlotCount> equipped{};
    // Which armor slots hold SOMETHING, whether or not that something is armour
    // this build can name. A mob head on the head, an elytra on the back or a
    // piece whose name did not come back readable all occupy the slot, and a
    // spare for that slot is genuinely spare. Requiring a *wearable* worn piece
    // instead threw those spares away from the drop: the whole "throw
    // everything that is not worn" feature skipped slot after slot and looked
    // like it did nothing at all.
    std::array<bool, aa::kArmorSlotCount> slotOccupied{};
    bool sawArmorStack = false;
    for (std::size_t i = 0; i < aa::kArmorSlotCount; ++i) {
        const void* stack = getTakeable(manager, BedrockSlotData{"armor_items", static_cast<int>(i)});
        if (!isValidPtr(stack) || stack == missingSentinel) continue;
        sawArmorStack = true;
        void* wornItem = nullptr;
        slotOccupied[i] = isStackNonEmpty(stack, wornItem);
        equipped[i] = inspectItemStack(stack);
    }
    if (!sawArmorStack) { gate = DropGate::ArmorSlotsUnreadable; return false; }

    std::array<aa::ArmorPiece, aa::kTotalInventorySlots> inventory{};
    const InventoryScan scan =
        scanInventoryGrid(manager, collections, getTakeable, missingSentinel, inventory);
    if (!scan.answered) { gate = DropGate::InventoryScanFailed; return false; }
    const bool useCombined = scan.useCombined;

    // Every piece that is not worn is a candidate, including spares that are
    // as good as or better than the worn set: this rule is not "clear loss",
    // it is "left over". The container rule's margin, its session scope and
    // its enchantment guards all protect armor the player chose to keep, which
    // is not what an explicit drop asks for. Weakest first still decides the
    // order, so junk clears before anything that might have been worth keeping.
    //
    // What the caller validated still holds: a readable worn set, a
    // cursor-free screen, an answered inventory scan and, one level down, a
    // verified vtable before any drop is made.
    aa::DisposalAction action{};
    double worstScore = 0.0;
    int armorPiecesSeen = 0;
    int filledInventorySlots = 0;
    for (std::size_t invIdx = 0; invIdx < aa::kTotalInventorySlots; ++invIdx) {
        const aa::ArmorPiece& candidate = inventory[invIdx];
        if (!candidate.rawNameId.empty()) ++filledInventorySlots;
        if (!candidate.isWearableArmor()) continue;
        ++armorPiecesSeen;
        const std::size_t slotIdx = static_cast<std::size_t>(candidate.slot);
        if (slotIdx >= aa::kArmorSlotCount) continue;
        // An EMPTY armor slot means this piece is the best thing available for
        // it: it is about to be worn, not thrown away. This branch returns
        // before the equip path, so skipping it here is what keeps the module
        // from dropping the very piece it would have put on. "Empty" is about
        // the slot holding nothing at all - not about holding armour this build
        // recognises, which is the distinction that used to hide the feature.
        if (!slotOccupied[slotIdx]) continue;
        const double candScore = aa::scoreArmorPiece(candidate, cfg);
        if (!action.valid || candScore < worstScore - 1e-6) {
            worstScore = candScore;
            action.valid = true;
            action.sourceInventorySlot = static_cast<int>(invIdx);
            action.verdict = aa::DisposalVerdict::Dispose;
            action.candidateScore = candScore;
            action.wornScore = aa::scoreArmorPiece(equipped[slotIdx], cfg);
            action.expectedRawNameId = candidate.rawNameId;
            action.expectedDamage = candidate.damage;
        }
    }
    if (!action.valid) {
        // Two different situations, two different answers: a screen whose
        // pieces are all worn, and a screen where nothing could be identified
        // as armour at all (the name read failed). Reporting both as "nothing
        // spare" is what made the device report impossible to act on.
        gate = (armorPiecesSeen == 0 && filledInventorySlots > 0)
                   ? DropGate::UnclassifiedInventory
                   : DropGate::NothingNotWorn;
        gateSlots = filledInventorySlots;
        gateArmor = armorPiecesSeen;
        return false;
    }

    const BedrockSlotData srcSlot = inventorySlotData(useCombined, action.sourceInventorySlot);

    const bool dropped = recordDisposal(manager, action, nowMs, dropInventoryStack(manager, srcSlot));
    gate = dropped ? DropGate::None : DropGate::DropRefused;
    return dropped;
}

} // namespace

namespace {
// Records and reports a ground-drop refusal. Called from the screen tick, so it
// only logs when the answer changes for this manager.
void noteDropGate(void* manager, DropGate gate, int filledSlots, int armorPieces) {
    {
        std::lock_guard lock(s_stateMutex);
        if (s_state.lastDropGateManager == manager && s_state.lastDropGate == gate) return;
        s_state.lastDropGateManager = manager;
        s_state.lastDropGate = gate;
    }
    // The two counts are what separate "you are wearing everything you own" from
    // "the module could not read the item names", which are the same refusal to
    // the player and completely different bugs.
    AUTOARMOR_LOG("ground drop on this screen: %s (filled inventory slots=%d, "
                  "armour pieces=%d, manager=%p)",
                  describeDropGate(gate), filledSlots, armorPieces, manager);
}
} // namespace

void AutoArmorModule::onContainerTick(void* screenController) {
    if (!isValidPtr(screenController)) return;

    const std::uint64_t nowMs = steadyNowMs();
    {
        std::lock_guard lock(s_stateMutex);
        if (s_state.activeScreenController != screenController) {
            s_state.activeScreenController = screenController;
            s_state.rejectedManager = nullptr;
            s_state.cooldown.clearSlotBackoffs();
        }
        s_state.sawContainerTick = true;
        s_state.lastContainerTickMs = nowMs;
    }

    if (!enabled) return;
    ensureSignaturesResolved();

    const aa::Config cfg = snapshotConfig();
    if (cfg.mode == aa::OperatingMode::HotbarOnly) return;

    // Resolve ContainerManagerController* from ContainerScreenController + 0xE80.
    void* manager = nullptr;
    if (!readField(screenController, off::Inventory::ContainerScreenControllerManager, manager) ||
        !isValidPtr(manager)) {
        return;
    }

    {
        std::lock_guard lock(s_stateMutex);
        s_state.activeManager = manager;
        if (s_state.rejectedManager == manager) return;
        if (!s_state.cooldown.canAct(nowMs, cfg.equipDelayMs)) return;
    }

    // NOTE: On Bedrock Android 1.26.60.X client, ContainerManagerController::mSimulation
    // (+0x88) is always nullptr. handlePlaceOne/handleTakeAll/handleSwap all run the
    // non-simulation _transfer() path directly and flush ItemStackRequestScope automatically,
    // so we must NOT require +0x88 to be non-null.

    // Inspect ContainerManagerController::mContainers (+0x28) to learn which UI collections
    // this screen actually has, BEFORE calling any transfer method. On a Crafting Table,
    // "armor_items" is absent and calling _transfer("armor_items") would pass nullptr into
    // ContainerController::getItem and crash.
    //
    // This walk is read-only and fault-probed, and it calls no virtual, so it is safe to run
    // on a manager of any class. It has to come before the manager-class check further down:
    // that check only admits CraftingContainerManagerController and the base class, which is
    // right for equipping but throws away exactly the screens Clean Up exists for. A chest
    // has its own manager subclass, so with the check first Clean Up only ever fired on the
    // containers that happen to use the base class - a hopper worked, a chest never did.
    const ManagerCollectionInfo collections = inspectManagerCollections(manager);
    if (collections.inspectedMap && !collections.hasArmor) {
        // A storage screen: the player's armor slots are not part of it, so
        // nothing can be equipped here. It is, however, the only screen the
        // Clean Up rule can hand a piece back on, and the armor the player
        // wears is read from the player rather than from the screen.
        //
        // Running this without the manager-class check is sound because the
        // check guards a different hazard: _transfer("armor_items") on a
        // screen that has no such collection. Clean Up never names
        // "armor_items", and every collection it does name was just confirmed
        // present in the map above. Walking that map to its end and decoding
        // the game's own collection names out of it is itself the evidence
        // that this object really is a ContainerManagerController - a
        // stronger guarantee for this path than knowing the exact subclass,
        // because it verifies the very layout the path goes on to use.
        if (cfg.cleanUpArmor && collections.hasContainer) {
            if (runCleanUpOnContainerScreen(manager, collections, cfg, nowMs)) {
                m_disposeCount.fetch_add(1, std::memory_order_relaxed);
            }
            return;
        }
        std::lock_guard lock(s_stateMutex);
        s_state.rejectedManager = manager;
        return;
    }

    // The player's own inventory screen: the armor collection is present, so
    // this is not a storage visit. With Drop Armor On Ground enabled every
    // piece that is not being worn leaves through the game's own drop transfer
    // - exactly the gesture the player makes by dragging a piece out of this
    // screen. This reads its own flag, not Clean Up and not the target radio:
    // a player who wants the drop should not have to enable a rule that judges
    // pieces, and Clean Up should not silently start throwing things away.
    if (collections.inspectedMap && collections.hasArmor && cfg.dropArmorOnGround) {
        DropGate gate = DropGate::None;
        int gateSlots = 0;
        int gateArmor = 0;
        if (runDisposalOnOwnInventory(manager, collections, cfg, nowMs, gate, gateSlots, gateArmor)) {
            m_disposeCount.fetch_add(1, std::memory_order_relaxed);
            noteDropGate(manager, gate, gateSlots, gateArmor);
            return;
        }
        // Say why this screen was left alone, once per manager instead of every
        // frame: on a phone logcat is the only way to tell "the drop is off"
        // from "the drop is on but could not act". Nothing in the path above
        // can be observed by the player when it refuses, which is exactly why
        // the last two reports looked identical.
        if (gate != DropGate::NothingNotWorn || cfg.dropArmorOnGround) {
            noteDropGate(manager, gate, gateSlots, gateArmor);
        }
    }

    // Equipping only from here on. Filter out non-inventory container managers (Chest,
    // Furnace, Anvil, Shulker, Horse, Hud, Trade, etc.) when RTTI resolved
    // CraftingContainerManagerController / base ContainerManagerController destructors.
    // Both Survival and Creative player inventories use CraftingContainerManagerController
    // (or base ContainerManagerController), and "armor_items" in mContainers above already
    // distinguished Player Inventory from Crafting Table.
    if (s_craftingManagerDtor && s_baseManagerDtor && s_craftingManagerDtor != s_baseManagerDtor) {
        void* managerDtor = readVtableSlot(manager, 0);
        const std::uintptr_t dtorAddr = untagAddress(managerDtor);
        const bool isCraftingOrBase =
            dtorAddr == untagAddress(s_craftingManagerDtor) ||
            dtorAddr == untagAddress(s_baseManagerDtor);
        if (!isCraftingOrBase) {
            std::lock_guard lock(s_stateMutex);
            s_state.rejectedManager = manager;
            return;
        }
    }

    void* getTakeableRaw = readVtableSlot(manager, off::VTable::ContainerManagerControllerGetTakeableItemStackBase);
    void* handlePlaceOneRaw = readVtableSlot(manager, off::VTable::ContainerManagerControllerHandlePlaceOne);
    void* handleTakeAllRaw = readVtableSlot(manager, off::VTable::ContainerManagerControllerHandleTakeAll);
    void* handleSwapRaw = readVtableSlot(manager, off::VTable::ContainerManagerControllerHandleSwap);
    if (!getTakeableRaw || !handlePlaceOneRaw || !handleSwapRaw) return;

    auto getTakeable = reinterpret_cast<ContainerManagerGetTakeableFn>(getTakeableRaw);
    auto handlePlaceOne = reinterpret_cast<ContainerManagerHandlePlaceOneFn>(handlePlaceOneRaw);
    auto handleTakeAll = reinterpret_cast<ContainerManagerHandleTakeAllFn>(handleTakeAllRaw);
    auto handleSwap = reinterpret_cast<ContainerManagerHandleSwapFn>(handleSwapRaw);

    static constexpr std::string_view kMissingCollection = "__aa_missing__";
    static constexpr std::string_view kArmorCollection = "armor_items";
    static constexpr std::string_view kCursorCollection = "cursor_items";
    static constexpr std::string_view kHotbarCollection = "hotbar_items";
    static constexpr std::string_view kInventoryCollection = "inventory_items";
    static constexpr std::string_view kCombinedCollection = "combined_hotbar_and_inventory_items";

    const void* missingSentinel = getTakeable(manager, BedrockSlotData{kMissingCollection, 0});

    // Never interfere while the player is holding/dragging an item on their cursor.
    if (!collections.inspectedMap || collections.hasCursor) {
        const void* cursorStack = getTakeable(manager, BedrockSlotData{kCursorCollection, 0});
        void* cursorItem = nullptr;
        if (isValidPtr(cursorStack) && cursorStack != missingSentinel && isStackNonEmpty(cursorStack, cursorItem)) {
            return;
        }
    }

    // Read currently equipped armor (slots 0..3) from armor_items. Track raw non-empty
    // presence separately from classifyArmorItem().valid so wearing a non-armor head item
    // (mob skull, etc.) never false-triggers the Crafting Table fallback check.
    std::array<aa::ArmorPiece, aa::kArmorSlotCount> equipped{};
    std::array<bool, aa::kArmorSlotCount> armorSlotNonEmpty{};
    bool sawArmorCollectionPtr = collections.inspectedMap && collections.hasArmor;
    for (std::size_t i = 0; i < aa::kArmorSlotCount; ++i) {
        const void* stack = getTakeable(manager, BedrockSlotData{kArmorCollection, static_cast<int>(i)});
        if (isValidPtr(stack) && stack != missingSentinel) {
            sawArmorCollectionPtr = true;
            void* ctrlItem = nullptr;
            armorSlotNonEmpty[i] = isStackNonEmpty(stack, ctrlItem);
            equipped[i] = inspectItemStack(stack);
        }
    }

    // Fallback Crafting Table guard when mContainers map was not populated (e.g. host tests).
    if (!collections.inspectedMap) {
        void* trackedPlayer = nullptr;
        {
            std::lock_guard lock(s_stateMutex);
            trackedPlayer = s_state.trackedPlayer;
        }
        if (isValidPtr(trackedPlayer) && !isActorRemoved(trackedPlayer)) {
            if (void* liveArmor = readPlayerArmorContainer(trackedPlayer)) {
                const ContainerSlice liveSlots = readFillingContainer(liveArmor);
                if (liveSlots.count >= aa::kArmorSlotCount) {
                    for (std::size_t i = 0; i < aa::kArmorSlotCount; ++i) {
                        void* liveItem = nullptr;
                        if (isStackNonEmpty(liveSlots.stack(i), liveItem) && !armorSlotNonEmpty[i]) {
                            std::lock_guard lock(s_stateMutex);
                            s_state.rejectedManager = manager;
                            return;
                        }
                    }
                }
            }
        }
    }

    // Scan all 36 slots using the screen's UI collection layout:
    // Pocket UI ("combined_hotbar_and_inventory_items") vs Classic UI ("hotbar_items" + "inventory_items").
    std::array<aa::ArmorPiece, aa::kTotalInventorySlots> inventory{};
    bool useCombined = false;
    const bool tryCombined = !collections.inspectedMap || collections.hasCombined;
    if (tryCombined) {
        for (std::size_t rawSlot = 0; rawSlot < aa::kTotalInventorySlots; ++rawSlot) {
            const void* stack = getTakeable(manager, BedrockSlotData{kCombinedCollection, static_cast<int>(rawSlot)});
            if (isValidPtr(stack) && stack != missingSentinel) {
                useCombined = true;
                inventory[rawSlot] = inspectItemStack(stack);
            }
        }
    }

    if (!useCombined) {
        bool sawClassic = false;
        if (!collections.inspectedMap || collections.hasHotbar) {
            for (std::size_t rawSlot = 0; rawSlot < aa::kHotbarSlotCount; ++rawSlot) {
                const void* stack = getTakeable(manager, BedrockSlotData{kHotbarCollection, static_cast<int>(rawSlot)});
                if (isValidPtr(stack) && stack != missingSentinel) {
                    sawClassic = true;
                    inventory[rawSlot] = inspectItemStack(stack);
                }
            }
        }
        if (!collections.inspectedMap || collections.hasInventory) {
            for (std::size_t invIdx = 0; invIdx < aa::kTotalInventorySlots - aa::kHotbarSlotCount; ++invIdx) {
                const void* stack = getTakeable(manager, BedrockSlotData{kInventoryCollection, static_cast<int>(invIdx)});
                if (isValidPtr(stack) && stack != missingSentinel) {
                    sawClassic = true;
                    inventory[aa::kHotbarSlotCount + invIdx] = inspectItemStack(stack);
                }
            }
        }
        if (!sawClassic) return;
    }

    std::array<bool, aa::kArmorSlotCount> blocked{};
    {
        std::lock_guard lock(s_stateMutex);
        blocked = s_state.cooldown.blockedMask(nowMs);
    }

    const aa::EquipAction action = aa::selectBestAction(
        equipped, inventory, aa::kTotalInventorySlots, cfg, blocked);
    if (!action.valid) return;

    // Build source & target BedrockSlotData matching this screen's exact UI collection layout.
    BedrockSlotData srcSlot = [&]() -> BedrockSlotData {
        if (useCombined) {
            return BedrockSlotData{kCombinedCollection, action.sourceInventorySlot};
        }
        if (action.sourceInventorySlot < static_cast<int>(aa::kHotbarSlotCount)) {
            return BedrockSlotData{kHotbarCollection, action.sourceInventorySlot};
        }
        return BedrockSlotData{
            kInventoryCollection,
            action.sourceInventorySlot - static_cast<int>(aa::kHotbarSlotCount)};
    }();
    BedrockSlotData dstArmorSlot{kArmorCollection, static_cast<int>(action.targetArmorSlot)};

    bool ok = false;
    if (action.targetWasEmpty) {
        // Empty armor slot: move 1 item cleanly into armor_items via handlePlaceOne (slot 14),
        // falling back to handleTakeAll (slot 11). handleSwap requires both slots non-empty.
        ok = handlePlaceOne(manager, srcSlot, dstArmorSlot);
        if (!ok && handleTakeAll) {
            ok = handleTakeAll(manager, dstArmorSlot, srcSlot);
        }
    } else {
        // Occupied armor slot: atomic server-authoritative swap via handleSwap (slot 22).
        ok = handleSwap(manager, srcSlot, dstArmorSlot);
        if (ok) {
            // The piece that just came off is now loose in the inventory. It
            // entered the inventory during this session exactly as a looted
            // piece did, so the Clean Up rule may consider it - which is the
            // "then throw away what it took off" half of the feature.
            const aa::ArmorPiece& displaced =
                equipped[static_cast<std::size_t>(action.targetArmorSlot)];
            if (displaced.valid && !displaced.rawNameId.empty()) {
                bedrocktools::sdk::armorledger::recordArrived(
                    displaced.rawNameId, displaced.damage);
            }
        }
    }

    std::lock_guard lock(s_stateMutex);
    s_state.cooldown.recordAction(nowMs);
    if (ok) {
        m_equipCount.fetch_add(1, std::memory_order_relaxed);
    } else {
        if (!sawArmorCollectionPtr) {
            // None of armor_items[0..3] existed and equipping into armor_items failed -> non-armor container.
            s_state.rejectedManager = manager;
        }
        s_state.cooldown.recordSlotFailure(action.targetArmorSlot, nowMs);
    }
}

bool AutoArmorModule::onMenuConfigChanged(std::string_view key, std::string_view value) {
    bool handled = false;
    bool clearBackoffs = false;
    bool buttonChanged = false;
    {
        std::lock_guard lock(m_configMutex);
        if (key == "mode") {
            mode = static_cast<int>(aa::parseModeRadio(value, static_cast<aa::OperatingMode>(mode)));
            handled = true;
            clearBackoffs = true;
        } else if (key == "equipDelayMs") {
            int v = 0;
            if (parseIntString(value, v)) {
                equipDelayMs = aa::clampEquipDelayMs(v);
            }
            handled = true;
            clearBackoffs = true;
        } else if (key == "minDurabilityPercent") {
            int v = 0;
            if (parseIntString(value, v)) {
                minDurabilityPercent = aa::clampMinDurabilityPercent(v);
            }
            handled = true;
            clearBackoffs = true;
        } else if (key == "enchantPriority") {
            enchantPriority = static_cast<int>(
                aa::parseEnchantPriorityRadio(value, static_cast<aa::EnchantPriority>(enchantPriority)));
            handled = true;
            clearBackoffs = true;
        } else if (key == "keepElytra") {
            keepElytra = parseBoolString(value);
            handled = true;
            clearBackoffs = true;
        } else if (key == "keepCarvedPumpkin") {
            keepCarvedPumpkin = parseBoolString(value);
            handled = true;
            clearBackoffs = true;
        } else if (key == "avoidCurseOfBinding") {
            avoidCurseOfBinding = parseBoolString(value);
            handled = true;
            clearBackoffs = true;
        } else if (key == "restoreHotbarSlot") {
            restoreHotbarSlot = parseBoolString(value);
            handled = true;
        } else if (key == "equipWhileUsingItem") {
            equipWhileUsingItem = parseBoolString(value);
            handled = true;
        } else if (key == "preferThorns") {
            preferThorns = parseBoolString(value);
            handled = true;
            clearBackoffs = true;
        } else if (key == "cleanUpArmor") {
            cleanUpArmor = parseBoolString(value);
            handled = true;
            clearBackoffs = true;
        } else if (key == "dropArmorOnGround") {
            dropArmorOnGround = parseBoolString(value);
            handled = true;
            clearBackoffs = true;
        } else if (key == "disposalScope") {
            disposalScope = static_cast<int>(aa::parseDisposalScopeRadio(
                value, static_cast<aa::DisposalScope>(disposalScope)));
            handled = true;
            clearBackoffs = true;
        } else if (key == "keepEnchantedArmor") {
            keepEnchantedArmor = parseBoolString(value);
            handled = true;
            clearBackoffs = true;
        } else if (key == "keepAnyEnchanted") {
            keepAnyEnchanted = parseBoolString(value);
            handled = true;
            clearBackoffs = true;
        } else if (key == "showScreenButton") {
            showScreenButton = parseBoolString(value);
            handled = true;
            buttonChanged = true;
        }
    }
    if (clearBackoffs) {
        std::lock_guard lock(s_stateMutex);
        s_state.cooldown.clearSlotBackoffs();
        s_state.rejectedManager = nullptr;
    }
    // Outside the config lock: rebuilding the keycap calls into the launcher.
    if (buttonChanged) syncScreenButton();
    return handled;
}

void AutoArmorModule::saveConfig(nlohmann::json& j) {
    Module::saveConfig(j);
    std::lock_guard lock(m_configMutex);
    j["mode"] = aa::modeRadioValue(static_cast<aa::OperatingMode>(std::clamp(mode, 0, 2)));
    j["equipDelayMs"] = aa::clampEquipDelayMs(equipDelayMs);
    j["minDurabilityPercent"] = aa::clampMinDurabilityPercent(minDurabilityPercent);
    j["enchantPriority"] = aa::enchantPriorityRadioValue(
        static_cast<aa::EnchantPriority>(std::clamp(enchantPriority, 0, 4)));
    j["keepElytra"] = keepElytra;
    j["keepCarvedPumpkin"] = keepCarvedPumpkin;
    j["avoidCurseOfBinding"] = avoidCurseOfBinding;
    j["restoreHotbarSlot"] = restoreHotbarSlot;
    j["equipWhileUsingItem"] = equipWhileUsingItem;
    j["preferThorns"] = preferThorns;
    j["cleanUpArmor"] = cleanUpArmor;
    j["dropArmorOnGround"] = dropArmorOnGround;
    j["disposalScope"] = aa::disposalScopeRadioValue(
        static_cast<aa::DisposalScope>(std::clamp(disposalScope, 0, 2)));
    j["keepEnchantedArmor"] = keepEnchantedArmor;
    j["keepAnyEnchanted"] = keepAnyEnchanted;
    j["showScreenButton"] = showScreenButton;
}

void AutoArmorModule::loadConfig(const nlohmann::json& j) {
    Module::loadConfig(j);
    std::unique_lock lock(m_configMutex);

    auto loadBool = [&](const char* k, bool& dst) {
        if (j.contains(k) && j[k].is_boolean()) dst = j[k].get<bool>();
    };
    auto loadInt = [&](const char* k, int& dst, int lo, int hi) {
        if (!j.contains(k) || !j[k].is_number_integer()) return;
        dst = std::clamp(j[k].get<int>(), lo, hi);
    };

    if (j.contains("mode")) {
        if (j["mode"].is_string()) {
            mode = static_cast<int>(
                aa::parseModeRadio(j["mode"].get<std::string>(), static_cast<aa::OperatingMode>(mode)));
        } else if (j["mode"].is_number_integer()) {
            mode = std::clamp(j["mode"].get<int>(), 0, 2);
        }
    }
    loadInt("equipDelayMs", equipDelayMs, aa::kMinEquipDelayMs, aa::kMaxEquipDelayMs);
    loadInt("minDurabilityPercent", minDurabilityPercent,
            aa::kMinDurabilityPercentMin, aa::kMinDurabilityPercentMax);
    if (j.contains("enchantPriority")) {
        if (j["enchantPriority"].is_string()) {
            enchantPriority = static_cast<int>(aa::parseEnchantPriorityRadio(
                j["enchantPriority"].get<std::string>(),
                static_cast<aa::EnchantPriority>(enchantPriority)));
        } else if (j["enchantPriority"].is_number_integer()) {
            enchantPriority = std::clamp(j["enchantPriority"].get<int>(), 0, 4);
        }
    }
    loadBool("keepElytra", keepElytra);
    loadBool("keepCarvedPumpkin", keepCarvedPumpkin);
    loadBool("avoidCurseOfBinding", avoidCurseOfBinding);
    loadBool("restoreHotbarSlot", restoreHotbarSlot);
    loadBool("equipWhileUsingItem", equipWhileUsingItem);
    loadBool("preferThorns", preferThorns);
    loadBool("cleanUpArmor", cleanUpArmor);
    loadBool("dropArmorOnGround", dropArmorOnGround);
    loadBool("keepEnchantedArmor", keepEnchantedArmor);
    loadBool("keepAnyEnchanted", keepAnyEnchanted);
    loadBool("showScreenButton", showScreenButton);
    if (j.contains("disposalScope")) {
        if (j["disposalScope"].is_string()) {
            disposalScope = static_cast<int>(aa::parseDisposalScopeRadio(
                j["disposalScope"].get<std::string>(),
                static_cast<aa::DisposalScope>(disposalScope)));
        } else if (j["disposalScope"].is_number_integer()) {
            disposalScope = std::clamp(j["disposalScope"].get<int>(), 0, 2);
        }
    }
    lock.unlock();
    // A stored config can hide the keycap, so re-apply it once the fields are in.
    syncScreenButton();
}

void AutoArmorModule::setClockOverrideForTest(ClockFn fn) noexcept {
    s_clockOverride = fn;
}

void AutoArmorModule::setArmorContainerOverrideForTest(ArmorContainerFn fn) noexcept {
    s_armorContainerOverride = fn;
}

void AutoArmorModule::resetRuntimeForTest() noexcept {
    std::lock_guard lock(s_stateMutex);
    s_state = RuntimeState{};
    s_nbtTreeFind = nullptr;
    s_getRawNameId = nullptr;
    s_getDamageValue = nullptr;
    s_craftingManagerDtor = 0;
    s_baseManagerDtor = 0;
    s_gameModeUseItemFn = 0;
    s_survivalModeUseItemFn = 0;
    s_managerGetTakeableFn = 0;
    s_managerTakeAllFn = 0;
    s_managerPlaceOneFn = 0;
    s_managerSwapFn = 0;
    s_managerDropFn = 0;
}
