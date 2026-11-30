#include "autoarmor.hpp"

#include "core/memory/Hooks.hpp"
#include <bedrocktools/events/EventBus.hpp>
#include <bedrocktools/events/LocalPlayerTickEvent.hpp>
#include <bedrocktools/events/ScreenStateEvent.hpp>
#include <bedrocktools/memory/Signatures.hpp>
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
using ContainerScreenLeaveFn = void (*)(void* screenController);
using ContainerManagerGetTakeableFn = const void* (*)(void* manager, const BedrockSlotData& slot);
using ContainerManagerHandleTakeAllFn = bool (*)(void* manager, const BedrockSlotData& dst, const BedrockSlotData& src);
using ContainerManagerHandlePlaceOneFn = bool (*)(void* manager, const BedrockSlotData& src, const BedrockSlotData& dst);
using ContainerManagerHandleSwapFn = bool (*)(void* manager, const BedrockSlotData& slotA, const BedrockSlotData& slotB);

// Resolved game function pointers.
NbtTreeFindFn s_nbtTreeFind = nullptr;
ItemStackBaseGetRawNameIdFn s_getRawNameId = nullptr;
ItemStackBaseGetDamageValueFn s_getDamageValue = nullptr;
std::uintptr_t s_craftingManagerDtor = 0;
std::uintptr_t s_baseManagerDtor = 0;

// Native container screen hooks.
ContainerScreenTickFn s_containerTickOrig = nullptr;
ContainerScreenTickFn s_craftingTickOrig = nullptr;
ContainerScreenLeaveFn s_containerLeaveOrig = nullptr;
bedrocktools::hooks::Handle s_containerTickHook = nullptr;
bedrocktools::hooks::Handle s_craftingTickHook = nullptr;
bedrocktools::hooks::Handle s_containerLeaveHook = nullptr;

thread_local bool s_inContainerTick = false;

AutoArmorModule::ClockFn s_clockOverride = nullptr;
AutoArmorModule::ArmorContainerFn s_armorContainerOverride = nullptr;

struct RuntimeState {
    void* trackedPlayer = nullptr;
    int containerDepth = 0;
    int chatDepth = 0;
    bool sawContainerTick = false;
    std::uint64_t lastContainerTickMs = 0;
    void* activeScreenController = nullptr;
    void* rejectedManager = nullptr;
    aa::CooldownTracker cooldown{};
    aa::HotbarEquipStateMachine hotbarSm{};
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

bool isValidPtr(const void* ptr) noexcept {
    return untagAddress(ptr) >= 0x10000ULL;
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

bool invokeGameModeUseItem(void* player, void* itemStack) noexcept {
    if (!isValidPtr(player) || !isValidPtr(itemStack)) return false;
    void* gameMode = nullptr;
    if (!readField(player, off::Player::mGameMode, gameMode) || !isValidPtr(gameMode)) return false;
    void* useFn = readVtableSlot(gameMode, off::VTable::GameModeUseItem);
    if (!useFn) return false;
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

void containerScreenLeaveDetour(void* self) {
    if (AutoArmorModule* mod = g_autoArmorMod) {
        mod->onContainerLeave(self);
    }
    if (s_containerLeaveOrig) {
        s_containerLeaveOrig(self);
    }
}

} // namespace

AutoArmorModule::AutoArmorModule()
    : Module("Auto Armor", "Automatically equips and upgrades the best armor from your hotbar and inventory.") {
    hideInHudEditor = true;
    g_autoArmorMod = this;
}

AutoArmorModule::~AutoArmorModule() {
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

    if (!s_containerLeaveHook) {
        const std::uintptr_t baseLeave = pl::memory::resolveVtableFunction(
            "25ContainerScreenController",
            off::VTable::ContainerScreenControllerOnLeave,
            kMinecraftLibrary);
        if (baseLeave) {
            s_containerLeaveHook = bedrocktools::hooks::install(
                reinterpret_cast<void*>(baseLeave),
                reinterpret_cast<void*>(containerScreenLeaveDetour),
                reinterpret_cast<void**>(&s_containerLeaveOrig));
        }
    }
}

void AutoArmorModule::resetRuntimeState() {
    std::lock_guard lock(s_stateMutex);
    s_state.hotbarSm.reset();
    s_state.cooldown.reset();
    s_state.rejectedManager = nullptr;
}

void AutoArmorModule::onEnable() {
    ensureSignaturesResolved();
    installNativeHooks();
    resetRuntimeState();
}

void AutoArmorModule::onDisable() {
    resetRuntimeState();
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
    return cfg;
}

void AutoArmorModule::onScreenState(bool isContainer, bool opened, void* controller) {
    std::lock_guard lock(s_stateMutex);
    if (isContainer) {
        if (opened) {
            ++s_state.containerDepth;
            s_state.activeScreenController = controller;
            s_state.rejectedManager = nullptr;
            s_state.cooldown.clearSlotBackoffs();
        } else {
            if (s_state.containerDepth > 0) --s_state.containerDepth;
            if (s_state.containerDepth == 0) {
                s_state.sawContainerTick = false;
                s_state.activeScreenController = nullptr;
                s_state.rejectedManager = nullptr;
            }
        }
    } else {
        if (opened) {
            ++s_state.chatDepth;
        } else if (s_state.chatDepth > 0) {
            --s_state.chatDepth;
        }
    }
}

void AutoArmorModule::onContainerLeave(void* screenController) {
    std::lock_guard lock(s_stateMutex);
    if (!screenController || screenController == s_state.activeScreenController) {
        s_state.sawContainerTick = false;
        s_state.activeScreenController = nullptr;
        s_state.rejectedManager = nullptr;
    }
    if (s_state.containerDepth > 0) --s_state.containerDepth;
}

bool AutoArmorModule::isContainerOpen() const noexcept {
    std::lock_guard lock(s_stateMutex);
    if (s_state.containerDepth > 0) return true;
    if (s_state.sawContainerTick) {
        const std::uint64_t nowMs = steadyNowMs();
        if (nowMs >= s_state.lastContainerTickMs &&
            (nowMs - s_state.lastContainerTickMs) < kContainerTickStaleMs) {
            return true;
        }
    }
    return false;
}

bool AutoArmorModule::isChatOpen() const noexcept {
    std::lock_guard lock(s_stateMutex);
    return s_state.chatDepth > 0;
}

std::uint64_t AutoArmorModule::equipCount() const noexcept {
    return m_equipCount.load(std::memory_order_acquire);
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
            s_state.hotbarSm.reset();
            s_state.cooldown.reset();
            s_state.containerDepth = 0;
            s_state.chatDepth = 0;
            s_state.sawContainerTick = false;
            s_state.activeScreenController = nullptr;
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
        if (s_state.rejectedManager == manager) return;
        if (!s_state.cooldown.canAct(nowMs, cfg.equipDelayMs)) return;
    }

    // Filter out non-inventory container managers (Chest, Furnace, Anvil, Shulker, etc.)
    // when RTTI resolved CraftingContainerManagerController's unique destructor.
    if (s_craftingManagerDtor && s_craftingManagerDtor != s_baseManagerDtor) {
        void* managerDtor = readVtableSlot(manager, 0);
        if (reinterpret_cast<std::uintptr_t>(managerDtor) != s_craftingManagerDtor) {
            std::lock_guard lock(s_stateMutex);
            s_state.rejectedManager = manager;
            return;
        }
    }

    // Verify the manager's network/simulation handler (+0x88) and required vtable slots exist.
    void* netManager = nullptr;
    if (!readField(manager, off::Inventory::ContainerManagerControllerNetManager, netManager) ||
        !isValidPtr(netManager)) {
        return;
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
    const void* cursorStack = getTakeable(manager, BedrockSlotData{kCursorCollection, 0});
    void* cursorItem = nullptr;
    if (isValidPtr(cursorStack) && cursorStack != missingSentinel && isStackNonEmpty(cursorStack, cursorItem)) {
        return;
    }

    // Read currently equipped armor (slots 0..3) from armor_items, and cross-check
    // against the live player's ActorEquipmentComponent if available. If the player
    // is wearing armor in the world but armor_items returns empty for that slot,
    // this CraftingContainerManagerController is a Crafting Table (no armor_items).
    std::array<aa::ArmorPiece, aa::kArmorSlotCount> equipped{};
    bool sawArmorCollectionPtr = false;
    for (std::size_t i = 0; i < aa::kArmorSlotCount; ++i) {
        const void* stack = getTakeable(manager, BedrockSlotData{kArmorCollection, static_cast<int>(i)});
        if (isValidPtr(stack) && stack != missingSentinel) {
            sawArmorCollectionPtr = true;
            equipped[i] = inspectItemStack(stack);
        }
    }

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
                    if (isStackNonEmpty(liveSlots.stack(i), liveItem) && !equipped[i].valid) {
                        // World player has armor equipped in slot i, yet armor_items[i] is absent -> Crafting Table!
                        std::lock_guard lock(s_stateMutex);
                        s_state.rejectedManager = manager;
                        return;
                    }
                }
            }
        }
    }

    // Scan all 36 slots and auto-detect Pocket UI ("combined_hotbar_and_inventory_items")
    // vs Classic UI ("hotbar_items" 0..8 + "inventory_items" 0..26). Checking across all
    // slots avoids false negatives when slot 0 happens to be empty and getItem returns EMPTY_ITEM.
    std::array<aa::ArmorPiece, aa::kTotalInventorySlots> inventory{};
    bool useCombined = false;
    for (std::size_t rawSlot = 0; rawSlot < aa::kTotalInventorySlots; ++rawSlot) {
        const void* stack = getTakeable(manager, BedrockSlotData{kCombinedCollection, static_cast<int>(rawSlot)});
        if (isValidPtr(stack) && stack != missingSentinel) {
            useCombined = true;
            inventory[rawSlot] = inspectItemStack(stack);
        }
    }

    if (!useCombined) {
        bool sawClassic = false;
        for (std::size_t rawSlot = 0; rawSlot < aa::kHotbarSlotCount; ++rawSlot) {
            const void* stack = getTakeable(manager, BedrockSlotData{kHotbarCollection, static_cast<int>(rawSlot)});
            if (isValidPtr(stack) && stack != missingSentinel) {
                sawClassic = true;
                inventory[rawSlot] = inspectItemStack(stack);
            }
        }
        for (std::size_t invIdx = 0; invIdx < aa::kTotalInventorySlots - aa::kHotbarSlotCount; ++invIdx) {
            const void* stack = getTakeable(manager, BedrockSlotData{kInventoryCollection, static_cast<int>(invIdx)});
            if (isValidPtr(stack) && stack != missingSentinel) {
                sawClassic = true;
                inventory[aa::kHotbarSlotCount + invIdx] = inspectItemStack(stack);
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
        // with handleTakeAll (slot 11) and handleSwap (slot 22) fallbacks.
        ok = handlePlaceOne(manager, srcSlot, dstArmorSlot);
        if (!ok && handleTakeAll) {
            ok = handleTakeAll(manager, dstArmorSlot, srcSlot);
        }
        if (!ok) {
            ok = handleSwap(manager, srcSlot, dstArmorSlot);
        }
    } else {
        // Occupied armor slot: atomic server-authoritative swap via handleSwap (slot 22).
        ok = handleSwap(manager, srcSlot, dstArmorSlot);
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
    std::lock_guard lock(m_configMutex);
    if (key == "mode") {
        mode = static_cast<int>(aa::parseModeRadio(value, static_cast<aa::OperatingMode>(mode)));
        return true;
    }
    if (key == "equipDelayMs") {
        int v = 0;
        if (parseIntString(value, v)) {
            equipDelayMs = aa::clampEquipDelayMs(v);
        }
        return true;
    }
    if (key == "minDurabilityPercent") {
        int v = 0;
        if (parseIntString(value, v)) {
            minDurabilityPercent = aa::clampMinDurabilityPercent(v);
        }
        return true;
    }
    if (key == "enchantPriority") {
        enchantPriority = static_cast<int>(
            aa::parseEnchantPriorityRadio(value, static_cast<aa::EnchantPriority>(enchantPriority)));
        return true;
    }
    if (key == "keepElytra") {
        keepElytra = parseBoolString(value);
        return true;
    }
    if (key == "keepCarvedPumpkin") {
        keepCarvedPumpkin = parseBoolString(value);
        return true;
    }
    if (key == "avoidCurseOfBinding") {
        avoidCurseOfBinding = parseBoolString(value);
        return true;
    }
    if (key == "restoreHotbarSlot") {
        restoreHotbarSlot = parseBoolString(value);
        return true;
    }
    if (key == "equipWhileUsingItem") {
        equipWhileUsingItem = parseBoolString(value);
        return true;
    }
    if (key == "preferThorns") {
        preferThorns = parseBoolString(value);
        return true;
    }
    return false;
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
}

void AutoArmorModule::loadConfig(const nlohmann::json& j) {
    Module::loadConfig(j);
    std::lock_guard lock(m_configMutex);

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
}
