// Host end-to-end unit tests for AutoArmorModule (production autoarmor.cpp
// + autoarmor_logic.hpp).
// Build and run via ./scripts/run_tests.sh.

#include "modules/misc/autoarmor.cpp"

#include <bedrocktools/events/EventBus.hpp>
#include <bedrocktools/events/LocalPlayerTickEvent.hpp>
#include <bedrocktools/events/ScreenStateEvent.hpp>

#include <array>
#include <cassert>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <map>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace {

// Decode our LibcxxStringBox the exact same way libminecraftpe.so libc++ does!
std::string decodeLibcxxBox(const LibcxxStringBox& box) {
    if ((box.raw[0] & 1u) == 0u) {
        const std::size_t len = static_cast<std::size_t>(box.raw[0] >> 1);
        return std::string(reinterpret_cast<const char*>(box.raw + 1), len);
    }
    std::uint64_t sizeWord = 0;
    std::uint64_t ptrWord = 0;
    std::memcpy(&sizeWord, box.raw + 8, sizeof(sizeWord));
    std::memcpy(&ptrWord, box.raw + 16, sizeof(ptrWord));
    return std::string(reinterpret_cast<const char*>(static_cast<std::uintptr_t>(ptrWord)),
                       static_cast<std::size_t>(sizeWord));
}

template <typename T>
void writeAt(std::byte* buf, std::size_t offset, const T& value) {
    std::memcpy(buf + offset, &value, sizeof(T));
}

// ---------------------------------------------------------------------------
// Fake Bedrock Item, NBT, ItemStack, Container, Player, GameMode, and
// ContainerScreenController / ContainerManagerController fixtures
// ---------------------------------------------------------------------------
struct FakeNbtNode {
    alignas(8) std::array<std::byte, 0x70> bytes{};

    void setByte(std::int8_t v) {
        writeAt(bytes.data(), off::ShulkerPreview::NbtNodeType, std::uint32_t{1});
        writeAt(bytes.data(), off::ShulkerPreview::NbtNodeNumericValue, v);
    }
    void setShort(std::int16_t v) {
        writeAt(bytes.data(), off::ShulkerPreview::NbtNodeType, std::uint32_t{2});
        writeAt(bytes.data(), off::ShulkerPreview::NbtNodeNumericValue, v);
    }
    void setInt(std::int32_t v) {
        writeAt(bytes.data(), off::ShulkerPreview::NbtNodeType, std::uint32_t{3});
        writeAt(bytes.data(), off::ShulkerPreview::NbtNodeNumericValue, v);
    }
    void setList(const std::vector<void*>& ptrs) {
        writeAt(bytes.data(), off::ShulkerPreview::NbtNodeType, std::uint32_t{9});
        const auto begin = reinterpret_cast<std::uintptr_t>(ptrs.data());
        const auto end = reinterpret_cast<std::uintptr_t>(ptrs.data() + ptrs.size());
        writeAt(bytes.data(), off::ShulkerPreview::NbtNodeNumericValue, begin);
        writeAt(bytes.data(), off::ShulkerPreview::NbtNodeNumericValue + sizeof(void*), end);
    }
    void* ptr() { return bytes.data(); }
};

std::unordered_map<const void*, std::unordered_map<std::string, void*>> g_nbtTrees;
std::unordered_map<const void*, std::string> g_stackRawNames;
std::uint64_t g_nowMs = 1000ULL;

std::uint64_t fakeClockMs() { return g_nowMs; }

void* fakeNbtTreeFind(void* treeRoot, const NbtTreeKey* key) {
    auto it = g_nbtTrees.find(treeRoot);
    if (it == g_nbtTrees.end() || !key || !key->data) {
        return static_cast<std::byte*>(treeRoot) - off::ShulkerPreview::CompoundTagTreeRoot +
               off::ShulkerPreview::CompoundTagTreeEnd;
    }
    std::string k(key->data, key->len);
    auto entry = it->second.find(k);
    if (entry == it->second.end()) {
        return static_cast<std::byte*>(treeRoot) - off::ShulkerPreview::CompoundTagTreeRoot +
               off::ShulkerPreview::CompoundTagTreeEnd;
    }
    return entry->second;
}

std::string fakeGetRawNameId(void* stack) {
    auto it = g_stackRawNames.find(stack);
    return it == g_stackRawNames.end() ? std::string{} : it->second;
}

struct FakeStackNbt {
    alignas(8) std::array<std::byte, 0x30> rootCompound{};
    FakeNbtNode damageNode{};
    FakeNbtNode enchListNode{};
    std::vector<std::array<std::byte, 0x30>> entryCompounds{};
    std::vector<FakeNbtNode> idNodes{};
    std::vector<FakeNbtNode> lvlNodes{};
    std::vector<void*> entryPtrs{};

    void build(int damage, const std::vector<std::pair<int, int>>& enchants) {
        auto& rootMap = g_nbtTrees[rootCompound.data() + off::ShulkerPreview::CompoundTagTreeRoot];
        rootMap.clear();
        if (damage > 0) {
            damageNode.setInt(damage);
            rootMap["Damage"] = damageNode.ptr();
        }
        entryCompounds.clear();
        idNodes.clear();
        lvlNodes.clear();
        entryPtrs.clear();
        if (!enchants.empty()) {
            entryCompounds.resize(enchants.size());
            idNodes.resize(enchants.size());
            lvlNodes.resize(enchants.size());
            entryPtrs.reserve(enchants.size());
            for (std::size_t i = 0; i < enchants.size(); ++i) {
                idNodes[i].setShort(static_cast<std::int16_t>(enchants[i].first));
                lvlNodes[i].setShort(static_cast<std::int16_t>(enchants[i].second));
                auto& entryMap = g_nbtTrees[entryCompounds[i].data() + off::ShulkerPreview::CompoundTagTreeRoot];
                entryMap.clear();
                entryMap["id"] = idNodes[i].ptr();
                entryMap["lvl"] = lvlNodes[i].ptr();
                entryPtrs.push_back(entryCompounds[i].data());
            }
            enchListNode.setList(entryPtrs);
            rootMap["ench"] = enchListNode.ptr();
        }
    }
};

struct alignas(8) FakeItemStack {
    std::array<std::byte, off::Inventory::ItemStackSize> bytes{};

    void clear() {
        bytes.fill(std::byte{0});
        g_stackRawNames.erase(bytes.data());
    }
};

struct FakeItemDef {
    void* vtablePtr = nullptr; // offset 0: Item's vtable pointer!
    void* vtable[48]{};
    short maxDamage = 0;
    std::string descriptionId{};
    void* selfPtr = nullptr;   // acts as SharedCounter<Item> pointing to `this`!

    static const std::string& getDescId(const void* self) {
        return static_cast<const FakeItemDef*>(self)->descriptionId;
    }
    static short getMaxDmg(void* self) {
        return static_cast<FakeItemDef*>(self)->maxDamage;
    }

    FakeItemDef(const char* rawName, short maxDmg)
        : maxDamage(maxDmg), descriptionId(std::string("item.") + rawName + ".name") {
        vtable[off::Inventory::ItemGetDescriptionIdVtableIndex] = reinterpret_cast<void*>(&getDescId);
        vtable[off::VTable::ItemGetMaxDamage] = reinterpret_cast<void*>(&getMaxDmg);
        vtablePtr = vtable;
        selfPtr = this;
    }
};

void setFakeStack(
    FakeItemStack& slot,
    FakeItemDef* item,
    const std::string& rawName,
    std::uint8_t count = 1,
    FakeStackNbt* nbt = nullptr) {
    slot.clear();
    if (!item || count == 0) return;
    writeAt(slot.bytes.data(), off::Inventory::ItemStackItemCounter, &item->selfPtr);
    writeAt(slot.bytes.data(), off::Inventory::ItemStackCount, count);
    writeAt(slot.bytes.data(), off::Inventory::ItemStackValid, std::uint8_t{1});
    if (nbt) {
        writeAt(slot.bytes.data(), off::ShulkerPreview::ItemStackBaseUserData, nbt->rootCompound.data());
    }
    g_stackRawNames[slot.bytes.data()] = rawName;
}

void clearFakeStack(FakeItemStack& slot) {
    g_stackRawNames.erase(slot.bytes.data());
    slot.clear();
}

void swapFakeStacks(FakeItemStack& a, FakeItemStack& b) {
    std::string nameA = g_stackRawNames.count(a.bytes.data()) ? g_stackRawNames[a.bytes.data()] : std::string{};
    std::string nameB = g_stackRawNames.count(b.bytes.data()) ? g_stackRawNames[b.bytes.data()] : std::string{};
    std::swap(a.bytes, b.bytes);
    if (nameB.empty()) g_stackRawNames.erase(a.bytes.data());
    else g_stackRawNames[a.bytes.data()] = nameB;
    if (nameA.empty()) g_stackRawNames.erase(b.bytes.data());
    else g_stackRawNames[b.bytes.data()] = nameA;
}

// Distinct addresses standing in for the destructors of three manager
// classes. Only their identity matters.
int g_dtorMarkerCrafting = 0;
int g_dtorMarkerBase = 0;
int g_dtorMarkerChest = 0;

struct FakeFillingContainer {
    alignas(8) std::array<std::byte, 0x180> bytes{};
    std::vector<FakeItemStack> slots;

    explicit FakeFillingContainer(std::size_t n) : slots(n) {
        const auto begin = reinterpret_cast<std::uintptr_t>(slots.data());
        const auto end = reinterpret_cast<std::uintptr_t>(slots.data() + slots.size());
        writeAt(bytes.data(), off::Inventory::FillingContainerItems, begin);
        writeAt(bytes.data(), off::Inventory::FillingContainerItems + sizeof(void*), end);
    }

    void* ptr() { return bytes.data(); }
};

struct FakeGameMode {
    void* vtablePtr = nullptr;
    void* ownerPlayer = nullptr; // +0x08 == off::GameMode::mPlayer
    void* vtable[24]{};
    FakeFillingContainer* armor = nullptr;
    FakeFillingContainer* inv = nullptr;
    int* selectedSlotPtr = nullptr;
    bool succeed = true;
    int useCalls = 0;
    int lastUsedSlot = -1;
    std::uint32_t lastHand = 99;

    static bool useItemFn(void* self, void* itemStack, std::uint32_t handSlot) {
        auto* gm = static_cast<FakeGameMode*>(self);
        ++gm->useCalls;
        gm->lastHand = handSlot;
        gm->lastUsedSlot = gm->selectedSlotPtr ? *gm->selectedSlotPtr : -1;
        if (!gm->succeed || !gm->inv || !gm->armor) return false;
        // Locate stack in hotbar and swap with its armor slot (simulating HumanoidArmorItem::use).
        for (std::size_t i = 0; i < aa::kHotbarSlotCount && i < gm->inv->slots.size(); ++i) {
            if (gm->inv->slots[i].bytes.data() == itemStack) {
                const auto name = fakeGetRawNameId(itemStack);
                const auto piece = aa::classifyArmorItem(name);
                if (!piece.isWearableArmor()) return false;
                const auto armorIdx = static_cast<std::size_t>(piece.slot);
                swapFakeStacks(gm->inv->slots[i], gm->armor->slots[armorIdx]);
                return true;
            }
        }
        return false;
    }

    FakeGameMode() {
        vtable[off::VTable::GameModeUseItem] = reinterpret_cast<void*>(&useItemFn);
        vtablePtr = vtable;
    }
};
static_assert(offsetof(FakeGameMode, ownerPlayer) == off::GameMode::mPlayer);

struct FakePlayer {
    alignas(8) std::array<std::byte, 0xC00> bytes{};
    void* vtable[160]{};
    alignas(8) std::array<std::byte, 0x100> invProxy{};
    FakeFillingContainer inv{36};
    FakeFillingContainer armor{4};
    FakeGameMode gameMode{};
    int useDuration = 0;

    static int getUseDuration(void* self) {
        return static_cast<FakePlayer*>(self)->useDuration;
    }

    FakePlayer() {
        vtable[off::VTable::PlayerGetItemUseDuration] = reinterpret_cast<void*>(&getUseDuration);
        writeAt(bytes.data(), 0, static_cast<void*>(vtable));
        writeAt(bytes.data(), off::Actor::mRemoved, std::uint8_t{0});
        writeAt(bytes.data(), off::Inventory::PlayerInventory, static_cast<void*>(invProxy.data()));
        writeAt(bytes.data(), off::Player::mGameMode, static_cast<void*>(&gameMode));
        writeAt(invProxy.data(), off::Inventory::PlayerInventorySelectedSlot, std::int32_t{0});
        writeAt(invProxy.data(), off::Inventory::PlayerInventoryContainer, inv.ptr());
        gameMode.ownerPlayer = bytes.data();
        gameMode.armor = &armor;
        gameMode.inv = &inv;
        gameMode.selectedSlotPtr = reinterpret_cast<int*>(
            invProxy.data() + off::Inventory::PlayerInventorySelectedSlot);
    }

    int selectedSlot() const {
        std::int32_t s = 0;
        std::memcpy(&s, invProxy.data() + off::Inventory::PlayerInventorySelectedSlot, sizeof(s));
        return static_cast<int>(s);
    }

    void setSelectedSlot(int s) {
        const std::int32_t v = static_cast<std::int32_t>(s);
        writeAt(invProxy.data(), off::Inventory::PlayerInventorySelectedSlot, v);
    }

    void* ptr() { return bytes.data(); }
};

FakePlayer* g_activeFakePlayer = nullptr;
void* fakeArmorContainerOverride(void* player) {
    if (g_activeFakePlayer && player == g_activeFakePlayer->ptr()) {
        return g_activeFakePlayer->armor.ptr();
    }
    return nullptr;
}

struct alignas(8) FakeContainerMapNode {
    void* next = nullptr;                   // +0x00
    std::size_t hash = 0;                   // +0x08
    LibcxxStringBox key;                    // +0x10 (24 bytes)
    void* controllerPtr = nullptr;          // +0x28
    void* controlBlock = nullptr;           // +0x30

    FakeContainerMapNode(std::string_view name, void* ctrl) noexcept
        : key(name), controllerPtr(ctrl) {}
};
static_assert(offsetof(FakeContainerMapNode, next) == off::Inventory::ContainerMapNodeNext);
static_assert(offsetof(FakeContainerMapNode, key) == off::Inventory::ContainerMapNodeKey);
static_assert(offsetof(FakeContainerMapNode, controllerPtr) == off::Inventory::ContainerMapNodeControllerPtr);

// Fake ContainerManagerController + ContainerScreenController supporting both
// Classic UI ("hotbar_items"+"inventory_items") and Pocket UI ("combined_hotbar_and_inventory_items")
// AND simulating Bedrock's EMPTY_ITEM return for empty slots and client mSimulation == nullptr.
struct FakeContainerManager {
    alignas(8) std::array<std::byte, 0x100> bytes{};
    void* vtable[36]{};
    int dummyControllerToken = 1;
    std::vector<std::string> ownedKeyStrings;
    std::vector<FakeContainerMapNode> mapNodes;
    FakeItemStack emptySentinel{};
    FakeItemStack cursorSlot{};
    FakeFillingContainer* armor = nullptr;   // nullptr simulates Crafting Table / Chest!
    FakeFillingContainer* inv = nullptr;
    FakeFillingContainer* container = nullptr;  // the open chest/hopper grid
    bool pocketUi = false;
    bool returnEmptySentinelForEmptySlots = true; // stress-test Bedrock's empty-slot behavior!
    int placeOneCalls = 0;
    int takeAllCalls = 0;
    int swapCalls = 0;
    bool allowPlaceOne = true;
    bool allowSwap = true;

    // Stands in for the player's inventory screen manager, a subclass that
    // overrides a transfer slot instead of inheriting it. The drop guard must
    // still accept it: the slot's *position* is what proves the layout, not who
    // happens to implement the neighbouring transfers.
    bool overrideSwapsWithADifferentFunction = false;
    bool overridePlaceOneWithADifferentFunction = false;
    bool overrideDropWithADifferentFunction = false;

    // Drop path: what the game was asked to drop, and what it answered.
    int dropCalls = 0;
    int subclassDropCalls = 0;
    std::string lastDroppedCollection;
    int lastDroppedIndex = -1;
    ItemTransferAmountBox lastDropAmount{};
    bool allowDrop = true;

    void populateContainersMap(std::initializer_list<const char*> collectionNames) {
        ownedKeyStrings.clear();
        mapNodes.clear();
        ownedKeyStrings.reserve(collectionNames.size());
        mapNodes.reserve(collectionNames.size());
        for (const char* name : collectionNames) {
            ownedKeyStrings.emplace_back(name);
            mapNodes.emplace_back(ownedKeyStrings.back(), &dummyControllerToken);
        }
        for (std::size_t i = 0; i + 1 < mapNodes.size(); ++i) {
            mapNodes[i].next = &mapNodes[i + 1];
        }
        void* first = mapNodes.empty() ? nullptr : static_cast<void*>(&mapNodes[0]);
        const std::size_t count = mapNodes.size();
        writeAt(bytes.data(), off::Inventory::ContainerManagerControllerContainersFirstNode, first);
        writeAt(bytes.data(), off::Inventory::ContainerManagerControllerContainersSize, count);
    }

    FakeItemStack* resolveSlot(const BedrockSlotData& slot) {
        const std::string name = decodeLibcxxBox(slot.collectionName);
        const int idx = slot.collectionIndex;
        if (name == "armor_items") {
            if (!armor || idx < 0 || idx >= 4) return nullptr;
            return &armor->slots[static_cast<std::size_t>(idx)];
        }
        if (name == "cursor_items") {
            return idx == 0 ? &cursorSlot : nullptr;
        }
        if (name == "container_items") {
            if (!container || idx < 0 || idx >= static_cast<int>(container->slots.size())) {
                return nullptr;
            }
            return &container->slots[static_cast<std::size_t>(idx)];
        }
        if (pocketUi) {
            if (name == "combined_hotbar_and_inventory_items" && inv && idx >= 0 && idx < 36) {
                return &inv->slots[static_cast<std::size_t>(idx)];
            }
            return nullptr;
        } else {
            if (name == "hotbar_items" && inv && idx >= 0 && idx < 9) {
                return &inv->slots[static_cast<std::size_t>(idx)];
            }
            if (name == "inventory_items" && inv && idx >= 0 && idx < 27) {
                return &inv->slots[static_cast<std::size_t>(9 + idx)];
            }
            return nullptr;
        }
    }

    static const void* getTakeable(void* self, const BedrockSlotData& slot) {
        auto* mgr = static_cast<FakeContainerManager*>(self);
        FakeItemStack* found = mgr->resolveSlot(slot);
        if (!found) return mgr->emptySentinel.bytes.data();
        if (mgr->returnEmptySentinelForEmptySlots) {
            std::uint8_t count = 0;
            std::memcpy(&count, found->bytes.data() + off::Inventory::ItemStackCount, 1);
            if (count == 0) return mgr->emptySentinel.bytes.data();
        }
        return found->bytes.data();
    }

    static bool handlePlaceOne(void* self, const BedrockSlotData& src, const BedrockSlotData& dst) {
        auto* mgr = static_cast<FakeContainerManager*>(self);
        ++mgr->placeOneCalls;
        if (!mgr->allowPlaceOne) return false;
        FakeItemStack* s = mgr->resolveSlot(src);
        FakeItemStack* d = mgr->resolveSlot(dst);
        if (!s || !d) return false;
        swapFakeStacks(*s, *d);
        return true;
    }

    static bool handleTakeAll(void* self, const BedrockSlotData& dst, const BedrockSlotData& src) {
        auto* mgr = static_cast<FakeContainerManager*>(self);
        ++mgr->takeAllCalls;
        FakeItemStack* s = mgr->resolveSlot(src);
        FakeItemStack* d = mgr->resolveSlot(dst);
        if (!s || !d) return false;
        swapFakeStacks(*s, *d);
        return true;
    }

    static bool handleSwap(void* self, const BedrockSlotData& slotA, const BedrockSlotData& slotB) {
        auto* mgr = static_cast<FakeContainerManager*>(self);
        ++mgr->swapCalls;
        if (!mgr->allowSwap) return false;
        FakeItemStack* a = mgr->resolveSlot(slotA);
        FakeItemStack* b = mgr->resolveSlot(slotB);
        if (!a || !b) return false;
        swapFakeStacks(*a, *b);
        return true;
    }

    static bool handleDrop(void* self, const BedrockSlotData& src,
                           ItemTransferAmountBox amount) {
        auto* mgr = static_cast<FakeContainerManager*>(self);
        ++mgr->dropCalls;
        mgr->lastDroppedCollection = decodeLibcxxBox(src.collectionName);
        mgr->lastDroppedIndex = src.collectionIndex;
        mgr->lastDropAmount = amount;
        if (!mgr->allowDrop) return false;
        FakeItemStack* stack = mgr->resolveSlot(src);
        if (!stack) return false;
        // The whole stack leaves the inventory, exactly as a manual drop does.
        clearFakeStack(*stack);
        return true;
    }

    // Only ever used as a distinct address: the point is that it is not the
    // base class's handleSwap.
    static bool subclassOnlyTransfer(void*, const BedrockSlotData&, const BedrockSlotData&) {
        return true;
    }

    static bool subclassOnlyDrop(void* self, const BedrockSlotData&,
                                 ItemTransferAmountBox amount) {
        auto* mgr = static_cast<FakeContainerManager*>(self);
        ++mgr->subclassDropCalls;
        mgr->lastDropAmount = amount;
        return true;
    }

    FakeContainerManager() { buildVtable(); }

    // Rebuilt by the subclass test, which needs the override in place in the
    // table itself rather than as a flag the constructor has already passed.
    void buildVtable() {
        vtable[off::VTable::ContainerManagerControllerGetTakeableItemStackBase] = reinterpret_cast<void*>(&getTakeable);
        vtable[off::VTable::ContainerManagerControllerHandleTakeAll] = reinterpret_cast<void*>(&handleTakeAll);
        vtable[off::VTable::ContainerManagerControllerHandlePlaceOne] =
            reinterpret_cast<void*>(overridePlaceOneWithADifferentFunction
                                        ? &subclassOnlyTransfer
                                        : &handlePlaceOne);
        vtable[off::VTable::ContainerManagerControllerHandleSwap] =
            reinterpret_cast<void*>(overrideSwapsWithADifferentFunction
                                        ? &subclassOnlyTransfer
                                        : &handleSwap);
        vtable[off::VTable::ContainerManagerControllerHandleDrop] =
            reinterpret_cast<void*>(overrideDropWithADifferentFunction
                                        ? &subclassOnlyDrop
                                        : &handleDrop);
        writeAt(bytes.data(), 0, static_cast<void*>(vtable));
        // Mirror real Bedrock 1.26.60.X Android client where mSimulation (+0x88) is nullptr.
        writeAt(bytes.data(), off::Inventory::ContainerManagerControllerSimulation, static_cast<void*>(nullptr));
    }

    void* ptr() { return bytes.data(); }
};

struct FakeContainerScreenController {
    alignas(8) std::array<std::byte, 0xF00> bytes{};

    explicit FakeContainerScreenController(FakeContainerManager* mgr) {
        writeAt(bytes.data(), off::Inventory::ContainerScreenControllerManager, mgr ? mgr->ptr() : nullptr);
    }

    void* ptr() { return bytes.data(); }
};

} // namespace

// Host stand-in for the RTTI lookup used to reject a drop slot that aliases a
// known base transfer. The guard must still accept subclass overrides.
void registerFakeManagerVtable() {
    pl::memory::setFakeVtableFunction(
        "26ContainerManagerController",
        off::VTable::ContainerManagerControllerGetTakeableItemStackBase,
        reinterpret_cast<std::uintptr_t>(&FakeContainerManager::getTakeable));
    pl::memory::setFakeVtableFunction(
        "26ContainerManagerController",
        off::VTable::ContainerManagerControllerHandleTakeAll,
        reinterpret_cast<std::uintptr_t>(&FakeContainerManager::handleTakeAll));
    pl::memory::setFakeVtableFunction(
        "26ContainerManagerController",
        off::VTable::ContainerManagerControllerHandlePlaceOne,
        reinterpret_cast<std::uintptr_t>(&FakeContainerManager::handlePlaceOne));
    pl::memory::setFakeVtableFunction(
        "26ContainerManagerController",
        off::VTable::ContainerManagerControllerHandleSwap,
        reinterpret_cast<std::uintptr_t>(&FakeContainerManager::handleSwap));
}

// Host stubs for bedrocktools::memory::resolve and bedrocktools::hooks.
namespace bedrocktools::memory {
std::uintptr_t resolve(SignatureId id) {
    switch (id) {
        case SignatureId::NbtTreeFind:
            return reinterpret_cast<std::uintptr_t>(&fakeNbtTreeFind);
        case SignatureId::ItemStackBaseGetRawNameId:
            return reinterpret_cast<std::uintptr_t>(&fakeGetRawNameId);
        default:
            return 0;
    }
}
} // namespace bedrocktools::memory

// ---------------------------------------------------------------------------
// Test cases
// ---------------------------------------------------------------------------
namespace {

void testLibcxxStringBoxAbi() {
    LibcxxStringBox shortBox("armor_items");
    assert((shortBox.raw[0] & 1u) == 0u);
    assert(decodeLibcxxBox(shortBox) == "armor_items");

    LibcxxStringBox classicInv("inventory_items");
    assert((classicInv.raw[0] & 1u) == 0u);
    assert(decodeLibcxxBox(classicInv) == "inventory_items");

    LibcxxStringBox longPocket("combined_hotbar_and_inventory_items");
    assert((longPocket.raw[0] & 1u) == 1u);
    assert(decodeLibcxxBox(longPocket) == "combined_hotbar_and_inventory_items");
    std::cout << "[PASS] LibcxxStringBox ABI (SSO + Long)\n";
}

void testClassificationAndTierOrdering() {
    aa::Config cfg{};

    // Verify all 1.26.60.X armor materials including Copper Armor & Turtle Shell.
    const auto leatherC = aa::classifyArmorItem("leather_chestplate");
    const auto copperC = aa::classifyArmorItem("minecraft:copper_chestplate");
    const auto goldC = aa::classifyArmorItem("golden_chestplate");
    const auto chainC = aa::classifyArmorItem("chainmail_chestplate");
    const auto ironC = aa::classifyArmorItem("iron_chestplate");
    const auto diamondC = aa::classifyArmorItem("diamond_chestplate");
    const auto netheriteC = aa::classifyArmorItem("netherite_chestplate");

    assert(leatherC.isWearableArmor() && leatherC.slot == aa::ArmorSlot::Chestplate);
    assert(copperC.isWearableArmor() && copperC.tier == aa::ArmorTier::Copper && copperC.defense == 4);
    assert(goldC.isWearableArmor() && goldC.defense == 5);
    assert(chainC.isWearableArmor() && chainC.defense == 5);
    assert(ironC.isWearableArmor() && ironC.defense == 6);
    assert(diamondC.isWearableArmor() && diamondC.defense == 8 && diamondC.toughness == 2.0);
    assert(netheriteC.isWearableArmor() && netheriteC.defense == 8 && netheriteC.toughness == 3.0);

    assert(aa::scoreArmorPiece(leatherC, cfg) < aa::scoreArmorPiece(copperC, cfg));
    assert(aa::scoreArmorPiece(copperC, cfg) < aa::scoreArmorPiece(goldC, cfg));
    assert(aa::scoreArmorPiece(goldC, cfg) < aa::scoreArmorPiece(chainC, cfg));
    assert(aa::scoreArmorPiece(chainC, cfg) < aa::scoreArmorPiece(ironC, cfg));
    assert(aa::scoreArmorPiece(ironC, cfg) < aa::scoreArmorPiece(diamondC, cfg));
    assert(aa::scoreArmorPiece(diamondC, cfg) < aa::scoreArmorPiece(netheriteC, cfg));

    // Helmets: Leather < Gold < Copper < Chain < Iron < Turtle < Diamond < Netherite.
    const auto goldH = aa::classifyArmorItem("gold_helmet");
    const auto copperH = aa::classifyArmorItem("copper_helmet");
    const auto ironH = aa::classifyArmorItem("iron_helmet");
    const auto turtleH = aa::classifyArmorItem("turtle_helmet");
    const auto diamondH = aa::classifyArmorItem("diamond_helmet");
    assert(aa::scoreArmorPiece(goldH, cfg) < aa::scoreArmorPiece(copperH, cfg));
    assert(aa::scoreArmorPiece(copperH, cfg) < aa::scoreArmorPiece(ironH, cfg));
    assert(aa::scoreArmorPiece(ironH, cfg) < aa::scoreArmorPiece(turtleH, cfg));
    assert(aa::scoreArmorPiece(turtleH, cfg) < aa::scoreArmorPiece(diamondH, cfg));

    // Special items: Elytra & Carved Pumpkin are NOT auto-equipped as armor.
    const auto elytra = aa::classifyArmorItem("elytra");
    const auto pumpkin = aa::classifyArmorItem("carved_pumpkin");
    const auto sword = aa::classifyArmorItem("netherite_sword");
    assert(elytra.isElytra() && !elytra.isWearableArmor());
    assert(pumpkin.isCarvedPumpkin() && !pumpkin.isWearableArmor());
    assert(!sword.valid);
    std::cout << "[PASS] Classification & 1.26.60.X tier ordering (incl. Copper & Turtle)\n";
}

void testEnchantmentsAndPriorityPresets() {
    aa::Config balanced{};
    auto ironProt4 = aa::classifyArmorItem("iron_chestplate");
    ironProt4.enchants.applyEnchant(aa::kEnchantProtection, 4);
    ironProt4.enchants.applyEnchant(aa::kEnchantUnbreaking, 3);
    ironProt4.enchants.applyEnchant(aa::kEnchantMending, 1);

    auto diamondPlain = aa::classifyArmorItem("diamond_chestplate");
    auto diamondProt2 = aa::classifyArmorItem("diamond_chestplate");
    diamondProt2.enchants.applyEnchant(aa::kEnchantProtection, 2);

    // God-enchanted Iron outperforms plain Diamond, while Prot II Diamond wins back.
    assert(aa::scoreArmorPiece(ironProt4, balanced) > aa::scoreArmorPiece(diamondPlain, balanced));
    assert(aa::scoreArmorPiece(diamondProt2, balanced) > aa::scoreArmorPiece(ironProt4, balanced));

    // Blast Priority preset (Crystal PvP): Blast Prot IV beats Prot IV.
    aa::Config blastCfg{};
    blastCfg.enchantPriority = aa::EnchantPriority::Blast;
    auto netheriteProt4 = aa::classifyArmorItem("netherite_leggings");
    netheriteProt4.enchants.applyEnchant(aa::kEnchantProtection, 4);
    auto netheriteBlast4 = aa::classifyArmorItem("netherite_leggings");
    netheriteBlast4.enchants.applyEnchant(aa::kEnchantBlastProtection, 4);
    assert(aa::scoreArmorPiece(netheriteProt4, balanced) > aa::scoreArmorPiece(netheriteBlast4, balanced));
    assert(aa::scoreArmorPiece(netheriteBlast4, blastCfg) > aa::scoreArmorPiece(netheriteProt4, blastCfg));

    // Fire Priority preset (Nether): Fire Prot IV beats Prot IV.
    aa::Config fireCfg{};
    fireCfg.enchantPriority = aa::EnchantPriority::Fire;
    auto netheriteFire4 = aa::classifyArmorItem("netherite_boots");
    netheriteFire4.enchants.applyEnchant(aa::kEnchantFireProtection, 4);
    auto netheriteBootsProt4 = aa::classifyArmorItem("netherite_boots");
    netheriteBootsProt4.enchants.applyEnchant(aa::kEnchantProtection, 4);
    assert(aa::scoreArmorPiece(netheriteFire4, fireCfg) > aa::scoreArmorPiece(netheriteBootsProt4, fireCfg));

    // Prefer Thorns OFF ignores Thorns weight.
    aa::Config noThorns{};
    noThorns.preferThorns = false;
    auto dPlain = aa::classifyArmorItem("diamond_helmet");
    auto dThorns = aa::classifyArmorItem("diamond_helmet");
    dThorns.enchants.applyEnchant(aa::kEnchantThorns, 3);
    assert(aa::scoreArmorPiece(dThorns, balanced) > aa::scoreArmorPiece(dPlain, balanced));
    assert(std::abs(aa::scoreArmorPiece(dThorns, noThorns) - aa::scoreArmorPiece(dPlain, noThorns)) < 1e-6);

    std::cout << "[PASS] Enchantment scoring & priority presets\n";
}

void testSafetyGuardsAndDurabilityRescue() {
    aa::Config cfg{};
    std::array<aa::ArmorPiece, aa::kArmorSlotCount> equipped{};
    std::array<aa::ArmorPiece, aa::kTotalInventorySlots> inv{};

    // 1. Elytra & Carved Pumpkin protection.
    equipped[1] = aa::classifyArmorItem("elytra");
    equipped[0] = aa::classifyArmorItem("carved_pumpkin");
    inv[0] = aa::classifyArmorItem("netherite_chestplate");
    inv[1] = aa::classifyArmorItem("netherite_helmet");
    auto act = aa::selectBestAction(equipped, inv, 36, cfg);
    assert(!act.valid);

    // Turning off keepElytra lets Netherite chestplate replace Elytra.
    cfg.keepElytra = false;
    act = aa::selectBestAction(equipped, inv, 36, cfg);
    assert(act.valid && act.targetArmorSlot == aa::ArmorSlot::Chestplate && act.sourceInventorySlot == 0);
    cfg.keepElytra = true;

    // 2. Curse of Binding on equipped slot MUST NEVER be swapped out (even with avoidCurseOfBinding=false).
    equipped[0] = aa::classifyArmorItem("leather_helmet");
    equipped[0].enchants.applyEnchant(aa::kEnchantCurseOfBinding, 1);
    cfg.avoidCurseOfBinding = false;
    act = aa::selectBestAction(equipped, inv, 36, cfg);
    assert(!act.valid);

    // 3. Curse of Binding on candidate is skipped when avoidCurseOfBinding=true.
    equipped[0] = aa::ArmorPiece{};
    inv[1] = aa::classifyArmorItem("netherite_helmet");
    inv[1].enchants.applyEnchant(aa::kEnchantCurseOfBinding, 1);
    cfg.avoidCurseOfBinding = true;
    act = aa::selectBestAction(equipped, inv, 36, cfg);
    assert(!act.valid);

    // 4. Low-durability Mending rescue!
    // Equipped Netherite Prot IV Chestplate at 5% durability + backup Iron Chestplate at 100% -> RESCUE SWAP!
    cfg.minDurabilityPercent = 10;
    equipped[1] = aa::classifyArmorItem("netherite_chestplate");
    equipped[1].enchants.applyEnchant(aa::kEnchantProtection, 4);
    equipped[1].enchants.applyEnchant(aa::kEnchantMending, 1);
    equipped[1].damage = 570; // 22/592 = 3.7% < 10%
    inv[0] = aa::classifyArmorItem("iron_chestplate");
    inv[1] = aa::ArmorPiece{};
    act = aa::selectBestAction(equipped, inv, 36, cfg);
    assert(act.valid && act.isDurabilityRescue && act.targetArmorSlot == aa::ArmorSlot::Chestplate);

    // Candidate below threshold is NOT equipped.
    inv[0].damage = 230; // 10/240 = 4.1% < 10%
    act = aa::selectBestAction(equipped, inv, 36, cfg);
    assert(!act.valid);

    std::cout << "[PASS] Elytra/Pumpkin/Curse-of-Binding guards & durability rescue\n";
}

void testHotbarTwoTickEquipAndRestore() {
    AutoArmorModule::resetRuntimeForTest();
    AutoArmorModule::setClockOverrideForTest(&fakeClockMs);
    AutoArmorModule::setArmorContainerOverrideForTest(&fakeArmorContainerOverride);
    g_nbtTrees.clear();
    g_stackRawNames.clear();
    g_nowMs = 1000ULL;

    FakePlayer player{};
    g_activeFakePlayer = &player;

    FakeItemDef swordItem("diamond_sword", 1561);
    FakeItemDef ironChest("iron_chestplate", 240);
    FakeItemDef diamondChest("diamond_chestplate", 528);
    FakeItemDef netheriteHelm("netherite_helmet", 407);

    // Player holds Diamond Sword in slot 0, wears Iron Chestplate, picks up Diamond Chestplate in slot 4
    // and Netherite Helmet in slot 6.
    setFakeStack(player.inv.slots[0], &swordItem, "diamond_sword");
    setFakeStack(player.inv.slots[4], &diamondChest, "diamond_chestplate");
    setFakeStack(player.inv.slots[6], &netheriteHelm, "netherite_helmet");
    setFakeStack(player.armor.slots[1], &ironChest, "iron_chestplate");
    player.setSelectedSlot(0);

    AutoArmorModule mod;
    mod.setMasterEnabled(true);
    mod.equipDelayMs = 150;
    mod.onInit();

    // Tick 1: Empty helmet slot has highest priority over chestplate upgrade -> switches mSelected to slot 6!
    mod.onLocalPlayerTick(player.ptr());
    assert(player.selectedSlot() == 6);
    assert(player.gameMode.useCalls == 0); // waits 1 tick for MobEquipmentPacket sync!

    // Tick 2 (50ms later): calls GameMode::useItem(slot 6, Mainhand) AND restores mSelected back to 0 (sword)!
    g_nowMs += 50ULL;
    mod.onLocalPlayerTick(player.ptr());
    assert(player.gameMode.useCalls == 1);
    assert(player.gameMode.lastUsedSlot == 6);
    assert(player.gameMode.lastHand == 0u);
    assert(player.selectedSlot() == 0);
    assert(fakeGetRawNameId(player.armor.slots[0].bytes.data()) == "netherite_helmet");
    assert(mod.equipCount() == 1);

    // Tick 3 (50ms later): still within 150ms equipDelayMs -> must wait!
    g_nowMs += 50ULL;
    mod.onLocalPlayerTick(player.ptr());
    assert(player.selectedSlot() == 0);
    assert(player.gameMode.useCalls == 1);

    // Tick 4 (+150ms): upgrades Iron Chestplate -> Diamond Chestplate (slot 4)!
    g_nowMs += 150ULL;
    mod.onLocalPlayerTick(player.ptr());
    assert(player.selectedSlot() == 4);
    g_nowMs += 50ULL;
    mod.onLocalPlayerTick(player.ptr());
    assert(player.gameMode.useCalls == 2);
    assert(player.selectedSlot() == 0);
    assert(fakeGetRawNameId(player.armor.slots[1].bytes.data()) == "diamond_chestplate");
    assert(fakeGetRawNameId(player.inv.slots[4].bytes.data()) == "iron_chestplate"); // swapped cleanly!

    // While using an item (e.g. drawing bow / eating food), AutoArmor pauses hotbar swaps!
    FakeItemDef diamondBoots("diamond_boots", 429);
    setFakeStack(player.inv.slots[7], &diamondBoots, "diamond_boots");
    player.useDuration = 12;
    g_nowMs += 300ULL;
    mod.onLocalPlayerTick(player.ptr());
    assert(player.selectedSlot() == 0);
    assert(player.gameMode.useCalls == 2);

    // Finish eating -> equips boots cleanly!
    player.useDuration = 0;
    mod.onLocalPlayerTick(player.ptr());
    assert(player.selectedSlot() == 7);
    g_nowMs += 50ULL;
    mod.onLocalPlayerTick(player.ptr());
    assert(player.gameMode.useCalls == 3);
    assert(fakeGetRawNameId(player.armor.slots[3].bytes.data()) == "diamond_boots");

    // Manual scroll interruption: if user scrolls away during WaitingSelectSync, do NOT force slot back!
    FakeItemDef diamondLegs("diamond_leggings", 495);
    setFakeStack(player.inv.slots[8], &diamondLegs, "diamond_leggings");
    g_nowMs += 300ULL;
    mod.onLocalPlayerTick(player.ptr());
    assert(player.selectedSlot() == 8);
    player.setSelectedSlot(2); // user manually scrolled to slot 2!
    g_nowMs += 50ULL;
    mod.onLocalPlayerTick(player.ptr());
    assert(player.selectedSlot() == 2); // respected user!
    assert(player.gameMode.useCalls == 3);

    g_activeFakePlayer = nullptr;
    std::cout << "[PASS] Hotbar 2-tick equip, restore, delay, use-item pause & manual scroll respect\n";
}

void testOpenInventoryPocketAndClassicUi() {
    AutoArmorModule::resetRuntimeForTest();
    AutoArmorModule::setClockOverrideForTest(&fakeClockMs);
    AutoArmorModule::setArmorContainerOverrideForTest(&fakeArmorContainerOverride);
    g_nbtTrees.clear();
    g_stackRawNames.clear();
    g_nowMs = 5000ULL;

    FakePlayer player{};
    g_activeFakePlayer = &player;

    FakeItemDef copperHelm("copper_helmet", 121);
    FakeItemDef ironChest("iron_chestplate", 240);
    FakeItemDef diamondChest("diamond_chestplate", 528);
    FakeItemDef netheriteLegs("netherite_leggings", 555);
    FakeItemDef diamondBoots("diamond_boots", 429);
    FakeItemDef apple("apple", 0);

    // Test 1: Pocket UI ("combined_hotbar_and_inventory_items") with ALL 4 armor slots empty
    // AND hotbar slot 0 empty (verifies empty-slot EMPTY_ITEM sentinel handling!).
    setFakeStack(player.inv.slots[15], &copperHelm, "copper_helmet");
    setFakeStack(player.inv.slots[22], &ironChest, "iron_chestplate");
    setFakeStack(player.inv.slots[30], &netheriteLegs, "netherite_leggings");

    FakeContainerManager pocketMgr{};
    pocketMgr.armor = &player.armor;
    pocketMgr.inv = &player.inv;
    pocketMgr.pocketUi = true;
    pocketMgr.returnEmptySentinelForEmptySlots = true;
    FakeContainerScreenController pocketScreen(&pocketMgr);

    AutoArmorModule mod;
    mod.setMasterEnabled(true);
    mod.equipDelayMs = 100;
    mod.onInit();

    // First tick with item on cursor -> must pause!
    setFakeStack(pocketMgr.cursorSlot, &apple, "apple");
    mod.onContainerTick(pocketScreen.ptr());
    assert(pocketMgr.placeOneCalls == 0 && pocketMgr.swapCalls == 0);
    pocketMgr.cursorSlot.clear();

    // Empty slots filled in priority order: Netherite Leggings (highest score) -> Iron Chestplate -> Copper Helmet.
    mod.onContainerTick(pocketScreen.ptr());
    assert(pocketMgr.placeOneCalls == 1);
    assert(fakeGetRawNameId(player.armor.slots[2].bytes.data()) == "netherite_leggings");

    g_nowMs += 100ULL;
    mod.onContainerTick(pocketScreen.ptr());
    assert(pocketMgr.placeOneCalls == 2);
    assert(fakeGetRawNameId(player.armor.slots[1].bytes.data()) == "iron_chestplate");

    g_nowMs += 100ULL;
    mod.onContainerTick(pocketScreen.ptr());
    assert(pocketMgr.placeOneCalls == 3);
    assert(fakeGetRawNameId(player.armor.slots[0].bytes.data()) == "copper_helmet");

    // Now put Prot IV Diamond Chestplate in main inventory slot 19 -> must atomic-swap via handleSwap!
    FakeStackNbt prot4Nbt{};
    prot4Nbt.build(0, {{aa::kEnchantProtection, 4}, {aa::kEnchantMending, 1}});
    setFakeStack(player.inv.slots[19], &diamondChest, "diamond_chestplate", 1, &prot4Nbt);
    g_nowMs += 100ULL;
    mod.onContainerTick(pocketScreen.ptr());
    assert(pocketMgr.swapCalls == 1);
    assert(fakeGetRawNameId(player.armor.slots[1].bytes.data()) == "diamond_chestplate");
    assert(fakeGetRawNameId(player.inv.slots[19].bytes.data()) == "iron_chestplate");

    // Leave Pocket screen -> open Classic UI screen ("hotbar_items" + "inventory_items") with Boots in slot 25!
    mod.onContainerLeave(pocketScreen.ptr());
    assert(!mod.isContainerOpen());

    setFakeStack(player.inv.slots[25], &diamondBoots, "diamond_boots");
    FakeContainerManager classicMgr{};
    classicMgr.armor = &player.armor;
    classicMgr.inv = &player.inv;
    classicMgr.pocketUi = false;
    FakeContainerScreenController classicScreen(&classicMgr);

    g_nowMs += 200ULL;
    mod.onContainerTick(classicScreen.ptr());
    assert(classicMgr.placeOneCalls == 1);
    assert(fakeGetRawNameId(player.armor.slots[3].bytes.data()) == "diamond_boots");
    mod.onContainerLeave(classicScreen.ptr());

    // Test 2: Crafting Table (armor == nullptr, player already wears armor) -> rejected immediately with ZERO swap calls!
    FakeContainerManager tableMgr{};
    tableMgr.armor = nullptr;
    tableMgr.inv = &player.inv;
    tableMgr.pocketUi = false;
    FakeContainerScreenController tableScreen(&tableMgr);

    // Track player so cross-check knows player wears armor.
    mod.onLocalPlayerTick(player.ptr());
    g_nowMs += 200ULL;
    mod.onContainerTick(tableScreen.ptr());
    assert(tableMgr.placeOneCalls == 0 && tableMgr.swapCalls == 0);
    g_nowMs += 200ULL;
    mod.onContainerTick(tableScreen.ptr()); // still rejected!
    assert(tableMgr.placeOneCalls == 0 && tableMgr.swapCalls == 0);

    g_activeFakePlayer = nullptr;
    std::cout << "[PASS] Open-inventory Pocket UI, Classic UI, cursor pause & Crafting Table rejection\n";
}

// --- Clean Up Armor ---------------------------------------------------------
//
// Giving a player's item away cannot be undone, so every rule in the disposal
// decision is written to fail towards keeping the piece. These cases pin that
// down: what it refuses to touch, what it keeps, and the one case where it
// really does hand something over.
void testCleanUpArmorDecisionRules() {
    aa::Config on{};
    on.cleanUpArmor = true;

    std::array<aa::ArmorPiece, aa::kArmorSlotCount> worn{};
    worn[static_cast<std::size_t>(aa::ArmorSlot::Chestplate)] =
        aa::classifyArmorItem("netherite_chestplate");
    worn[static_cast<std::size_t>(aa::ArmorSlot::Helmet)] =
        aa::classifyArmorItem("diamond_helmet");

    const auto leatherChest = aa::classifyArmorItem("leather_chestplate");
    const auto diamondChest = aa::classifyArmorItem("diamond_chestplate");

    // 1. The rule is off by default: nothing is ever given away by accident.
    {
        aa::Config off{};
        assert(!off.cleanUpArmor);
        assert(aa::judgeDisposal(leatherChest, worn, true, off) == aa::DisposalVerdict::RuleOff);
    }

    // 2. A piece clearly beaten by what is worn, in scope, is handed back.
    assert(aa::judgeDisposal(leatherChest, worn, true, on) == aa::DisposalVerdict::Dispose);

    // 3. The same piece out of scope is kept: the default scope only covers
    //    what arrived during this container visit.
    assert(aa::judgeDisposal(leatherChest, worn, false, on) == aa::DisposalVerdict::OutOfScope);

    // 4. ...unless the scope is widened to any weaker piece.
    {
        aa::Config anyWeaker = on;
        anyWeaker.disposalScope = aa::DisposalScope::AnyWeaker;
        assert(aa::judgeDisposal(leatherChest, worn, false, anyWeaker) ==
               aa::DisposalVerdict::Dispose);
    }

    // 5. A real gap is a real gap: diamond under netherite is given away, the
    //    answer the feature was asked for.
    const std::size_t chestIdx = static_cast<std::size_t>(aa::ArmorSlot::Chestplate);
    assert(aa::scoreArmorPiece(diamondChest, on) < aa::scoreArmorPiece(worn[chestIdx], on));
    assert(aa::judgeDisposal(diamondChest, worn, true, on) == aa::DisposalVerdict::Dispose);

    // 6. A near-tie is kept as a spare. Gold and chainmail have the same
    //    defense and differ only by the tier tie-break, which is not a reason
    //    to give a player's armor away.
    {
        std::array<aa::ArmorPiece, aa::kArmorSlotCount> chainWorn{};
        chainWorn[chestIdx] = aa::classifyArmorItem("chainmail_chestplate");
        const auto goldChest = aa::classifyArmorItem("gold_chestplate");
        assert(aa::scoreArmorPiece(goldChest, on) <
               aa::scoreArmorPiece(chainWorn[chestIdx], on));
        assert(aa::judgeDisposal(goldChest, chainWorn, true, on) ==
               aa::DisposalVerdict::NotClearlyBeaten);
    }

    // 7. An empty armor slot means the piece is about to be worn, not binned.
    {
        std::array<aa::ArmorPiece, aa::kArmorSlotCount> bare{};
        assert(aa::judgeDisposal(leatherChest, bare, true, on) == aa::DisposalVerdict::SlotEmpty);
    }

    // 8. Things that are not wearable armor are never this rule's business,
    //    however worthless they look next to netherite.
    assert(aa::judgeDisposal(aa::classifyArmorItem("elytra"), worn, true, on) ==
           aa::DisposalVerdict::NotArmor);
    assert(aa::judgeDisposal(aa::classifyArmorItem("carved_pumpkin"), worn, true, on) ==
           aa::DisposalVerdict::NotArmor);
    assert(aa::judgeDisposal(aa::classifyArmorItem("netherite_sword"), worn, true, on) ==
           aa::DisposalVerdict::NotArmor);

    // 9. Mending, Thorns and real Protection keep a piece whatever the score
    //    says; a throwaway Protection I roll does not.
    {
        auto mending = aa::classifyArmorItem("leather_chestplate");
        mending.enchants.applyEnchant(aa::kEnchantMending, 1);
        assert(aa::judgeDisposal(mending, worn, true, on) == aa::DisposalVerdict::Protected);

        auto thorns = aa::classifyArmorItem("leather_chestplate");
        thorns.enchants.applyEnchant(aa::kEnchantThorns, 1);
        assert(aa::judgeDisposal(thorns, worn, true, on) == aa::DisposalVerdict::Protected);

        auto prot3 = aa::classifyArmorItem("leather_chestplate");
        prot3.enchants.applyEnchant(aa::kEnchantProtection, aa::kKeepProtectionAtLeast);
        assert(aa::judgeDisposal(prot3, worn, true, on) == aa::DisposalVerdict::Protected);

        auto prot1 = aa::classifyArmorItem("leather_chestplate");
        prot1.enchants.applyEnchant(aa::kEnchantProtection, 1);
        assert(aa::judgeDisposal(prot1, worn, true, on) == aa::DisposalVerdict::Dispose);

        // Turning the protection off lets even a Mending piece go.
        aa::Config noKeep = on;
        noKeep.keepEnchantedArmor = false;
        assert(aa::judgeDisposal(mending, worn, true, noKeep) == aa::DisposalVerdict::Dispose);
    }

    std::cout << "[PASS] Clean Up Armor decision rules\n";
}

// Picking which piece to hand over, and the one case that must never happen:
// giving away the very piece that is about to be equipped.
void testCleanUpArmorSelection() {
    aa::Config cfg{};
    cfg.cleanUpArmor = true;

    std::array<aa::ArmorPiece, aa::kArmorSlotCount> worn{};
    worn[static_cast<std::size_t>(aa::ArmorSlot::Chestplate)] =
        aa::classifyArmorItem("netherite_chestplate");
    worn[static_cast<std::size_t>(aa::ArmorSlot::Boots)] =
        aa::classifyArmorItem("netherite_boots");

    std::array<aa::ArmorPiece, aa::kTotalInventorySlots> inventory{};
    std::array<bool, aa::kTotalInventorySlots> inScope{};

    inventory[2] = aa::classifyArmorItem("iron_chestplate");   // beaten
    inventory[5] = aa::classifyArmorItem("leather_chestplate"); // beaten harder
    inventory[7] = aa::classifyArmorItem("leather_boots");      // beaten, out of scope
    inScope[2] = true;
    inScope[5] = true;
    inScope[7] = false;

    // The worst piece goes first, so the junk clears fastest.
    const aa::DisposalAction first =
        aa::selectDisposalAction(worn, inventory, inScope, aa::kTotalInventorySlots, cfg);
    assert(first.valid);
    assert(first.sourceInventorySlot == 5);
    assert(first.expectedRawNameId == "leather_chestplate");
    assert(first.candidateScore < first.wornScore);

    // With that one gone the iron is next; the out-of-scope boots are not.
    inventory[5] = aa::ArmorPiece{};
    inScope[5] = false;
    const aa::DisposalAction second =
        aa::selectDisposalAction(worn, inventory, inScope, aa::kTotalInventorySlots, cfg);
    assert(second.valid);
    assert(second.sourceInventorySlot == 2);

    inventory[2] = aa::ArmorPiece{};
    inScope[2] = false;
    const aa::DisposalAction none =
        aa::selectDisposalAction(worn, inventory, inScope, aa::kTotalInventorySlots, cfg);
    assert(!none.valid); // slot 7 stays: it never arrived this session

    // A piece the equip step is about to put on is never handed over in the
    // same breath, even when it is in scope and beaten on paper.
    {
        std::array<aa::ArmorPiece, aa::kArmorSlotCount> bareChest{};
        bareChest[static_cast<std::size_t>(aa::ArmorSlot::Boots)] =
            aa::classifyArmorItem("netherite_boots");

        std::array<aa::ArmorPiece, aa::kTotalInventorySlots> inv{};
        std::array<bool, aa::kTotalInventorySlots> scope{};
        inv[3] = aa::classifyArmorItem("leather_boots");
        scope[3] = true;

        aa::EquipAction equipping{};
        equipping.valid = true;
        equipping.sourceInventorySlot = 3;

        const aa::DisposalAction blocked = aa::selectDisposalAction(
            bareChest, inv, scope, aa::kTotalInventorySlots, cfg, equipping);
        assert(!blocked.valid);

        // Without the pending equip the same piece is fair game.
        const aa::DisposalAction allowed =
            aa::selectDisposalAction(bareChest, inv, scope, aa::kTotalInventorySlots, cfg);
        assert(allowed.valid && allowed.sourceInventorySlot == 3);
    }

    // The rule switched off selects nothing at all.
    {
        aa::Config off{};
        std::array<aa::ArmorPiece, aa::kTotalInventorySlots> inv{};
        std::array<bool, aa::kTotalInventorySlots> scope{};
        inv[0] = aa::classifyArmorItem("leather_chestplate");
        scope[0] = true;
        assert(!aa::selectDisposalAction(worn, inv, scope, aa::kTotalInventorySlots, off).valid);
    }

    std::cout << "[PASS] Clean Up Armor selection order and equip precedence\n";
}

// ---------------------------------------------------------------------------
// On-screen keycap
// ---------------------------------------------------------------------------
// The module has no overlay of its own, so without this button the only way
// to switch it off mid-game is to leave the world and open the mod menu.

void testScreenToggleButton() {
    auto& registry = pl::modmenu::fakeButtons();
    registry.reset();

    AutoArmorModule mod;
    mod.moduleId = "autoarmor.AutoArmor";

    // Registered as soon as the launcher has the module, showing "off".
    mod.onMenuRegistered();
    const auto* button = registry.find("autoarmor_toggle");
    assert(button != nullptr);
    assert(mod.screenButtonRegistered());
    assert(button->moduleId == "autoarmor.AutoArmor");
    assert(button->icon.find("#D0D0D0") != std::string::npos);
    assert(button->icon.find("#7CFF7C") == std::string::npos);

    // A tap switches the module on and repaints the keycap green.
    assert(registry.fire("autoarmor_toggle"));
    assert(mod.masterEnabled);
    assert(mod.enabled);
    button = registry.find("autoarmor_toggle");
    assert(button != nullptr);
    assert(button->icon.find("#7CFF7C") != std::string::npos);

    // Tapping again switches it back off.
    assert(registry.fire("autoarmor_toggle"));
    assert(!mod.masterEnabled);
    assert(!mod.enabled);
    assert(registry.find("autoarmor_toggle")->icon.find("#D0D0D0") != std::string::npos);

    // Toggling from the mod menu instead of the button keeps the keycap
    // honest: a Toggle-behaviour button could not do this, because the
    // launcher owns that state and offers no way to push one into it.
    mod.setMasterEnabled(true);
    assert(registry.find("autoarmor_toggle")->icon.find("#7CFF7C") != std::string::npos);
    mod.setMasterEnabled(false);
    assert(registry.find("autoarmor_toggle")->icon.find("#D0D0D0") != std::string::npos);

    // Re-applying an unchanged state does not churn the launcher's registry.
    const int registered = registry.registerCount["autoarmor_toggle"];
    mod.syncScreenButton();
    mod.syncScreenButton();
    assert(registry.registerCount["autoarmor_toggle"] == registered);

    // Switching the setting off removes the button; switching it back on
    // restores it, and the stored config survives a round trip.
    assert(mod.onMenuConfigChanged("showScreenButton", "false"));
    assert(!registry.has("autoarmor_toggle"));
    assert(!mod.screenButtonRegistered());

    nlohmann::json saved;
    mod.saveConfig(saved);
    assert(saved.contains("showScreenButton"));
    assert(saved["showScreenButton"].get<bool>() == false);

    AutoArmorModule restored;
    restored.moduleId = "autoarmor.AutoArmor";
    restored.loadConfig(saved);
    assert(!registry.has("autoarmor_toggle"));

    saved["showScreenButton"] = true;
    restored.loadConfig(saved);
    assert(registry.has("autoarmor_toggle"));

    registry.reset();
    std::cout << "[PASS] on-screen keycap registers, follows the module and can be hidden\n";
}

void testConfigPersistenceAndMenuCallbacks() {
    AutoArmorModule mod;
    assert(mod.onMenuConfigChanged("mode", "Inventory Only"));
    assert(mod.onMenuConfigChanged("equipDelayMs", "250"));
    assert(mod.onMenuConfigChanged("minDurabilityPercent", "15"));
    assert(mod.onMenuConfigChanged("enchantPriority", "Blast"));
    assert(mod.onMenuConfigChanged("keepElytra", "false"));
    assert(mod.onMenuConfigChanged("keepCarvedPumpkin", "false"));
    assert(mod.onMenuConfigChanged("avoidCurseOfBinding", "false"));
    assert(mod.onMenuConfigChanged("restoreHotbarSlot", "false"));
    assert(mod.onMenuConfigChanged("equipWhileUsingItem", "true"));
    assert(mod.onMenuConfigChanged("preferThorns", "false"));
    assert(mod.onMenuConfigChanged("cleanUpArmor", "true"));
    assert(mod.onMenuConfigChanged("dropArmorOnGround", "true"));
    assert(mod.onMenuConfigChanged("dropDelayMs", "350"));
    assert(mod.onMenuConfigChanged("disposalScope", "Any Weaker"));
    assert(mod.onMenuConfigChanged("keepEnchantedArmor", "false"));
    assert(mod.onMenuConfigChanged("keepAnyEnchanted", "false"));

    nlohmann::json saved;
    mod.saveConfig(saved);
    // LeviLauncher ConfigType::Radio requires numeric "<selectedIndex>,<opt0>,<opt1>,...".
    assert(saved["mode"].get<std::string>() == "1,Smart,Inventory Only,Hotbar Only");
    assert(saved["enchantPriority"].get<std::string>() == "2,Balanced,Protection,Blast,Fire,Projectile");
    assert(saved["equipDelayMs"].get<int>() == 250);
    assert(saved["minDurabilityPercent"].get<int>() == 15);
    assert(saved["disposalScope"].get<std::string>() ==
           "1,This Chest Only,Any Weaker,All Spare Armor");
    // The old "Disposal Target" radio is gone: nothing under Clean Up selects a
    // drop any more, so the key is not written at all.
    assert(!saved.contains("disposalTarget"));
    assert(saved["keepAnyEnchanted"].get<bool>() == false);
    // The ground drop persists under its own key, independent of cleanUpArmor.
    assert(saved["dropArmorOnGround"].get<bool>() == true);
    assert(saved["dropDelayMs"].get<int>() == 350);

    AutoArmorModule restored;
    restored.loadConfig(saved);
    const auto cfg = restored.snapshotConfig();
    assert(cfg.mode == aa::OperatingMode::InventoryOnly);
    assert(cfg.equipDelayMs == 250);
    assert(cfg.minDurabilityPercent == 15);
    assert(cfg.enchantPriority == aa::EnchantPriority::Blast);
    assert(!cfg.keepElytra);
    assert(!cfg.keepCarvedPumpkin);
    assert(!cfg.avoidCurseOfBinding);
    assert(!cfg.restoreHotbarSlot);
    assert(cfg.equipWhileUsingItem);
    assert(!cfg.preferThorns);
    assert(cfg.cleanUpArmor);
    assert(cfg.dropArmorOnGround);
    assert(cfg.dropDelayMs == 350);
    assert(cfg.disposalScope == aa::DisposalScope::AnyWeaker);
    assert(!cfg.keepEnchantedArmor);
    assert(!cfg.keepAnyEnchanted);

    // Clean Up Armor must be off on a config that predates it, so updating
    // never silently starts giving a player's spare armor away.
    {
        nlohmann::json legacy = saved;
        legacy.erase("cleanUpArmor");
        legacy.erase("dropArmorOnGround");
        legacy.erase("disposalScope");
        legacy.erase("keepEnchantedArmor");
        legacy.erase("keepAnyEnchanted");
        AutoArmorModule upgraded;
        upgraded.loadConfig(legacy);
        const auto legacyCfg = upgraded.snapshotConfig();
        assert(!legacyCfg.cleanUpArmor);
        // The drop is a separate feature and is off on any config that predates
        // it: an upgrade must never start throwing armor away.
        assert(!legacyCfg.dropArmorOnGround);
        assert(legacyCfg.disposalScope == aa::DisposalScope::SessionLoot);
        assert(legacyCfg.keepEnchantedArmor);
        // Nothing starts being dropped on an upgrade, and an old config that
        // still carries "disposalTarget" is simply ignored.
        assert(!legacyCfg.dropArmorOnGround);
        assert(legacyCfg.keepAnyEnchanted);
    }

    // The third radio option round-trips through both encodings.
    assert(restored.onMenuConfigChanged("disposalScope", "All Spare Armor"));
    assert(restored.snapshotConfig().disposalScope == aa::DisposalScope::AllSpare);
    assert(restored.onMenuConfigChanged("disposalScope", "2"));
    assert(restored.snapshotConfig().disposalScope == aa::DisposalScope::AllSpare);
    // A stored config from a build that still had the radio loads without
    // complaint, and the stale key does not bring the behaviour back.
    nlohmann::json stale;
    stale["disposalTarget"] = "1,Open Container,Drop On Ground";
    AutoArmorModule fromStale;
    fromStale.loadConfig(stale);
    assert(!fromStale.snapshotConfig().dropArmorOnGround);

    // Verify numeric index radio updates (as sent by LeviLauncher) and legacy label configs.
    assert(restored.onMenuConfigChanged("mode", "0"));
    assert(restored.snapshotConfig().mode == aa::OperatingMode::Smart);
    assert(restored.onMenuConfigChanged("mode", "2"));
    assert(restored.snapshotConfig().mode == aa::OperatingMode::HotbarOnly);
    assert(restored.onMenuConfigChanged("enchantPriority", "4"));
    assert(restored.snapshotConfig().enchantPriority == aa::EnchantPriority::Projectile);

    nlohmann::json legacy;
    legacy["mode"] = "Inventory Only,Smart,Inventory Only,Hotbar Only";
    legacy["enchantPriority"] = "Fire,Balanced,Protection,Blast,Fire,Projectile";
    restored.loadConfig(legacy);
    assert(restored.snapshotConfig().mode == aa::OperatingMode::InventoryOnly);
    assert(restored.snapshotConfig().enchantPriority == aa::EnchantPriority::Fire);

    // Out-of-range clamp check.
    assert(restored.onMenuConfigChanged("equipDelayMs", "99999"));
    assert(restored.onMenuConfigChanged("dropDelayMs", "99999"));
    assert(restored.onMenuConfigChanged("dropDelayMs", "-20"));
    assert(restored.onMenuConfigChanged("minDurabilityPercent", "-20"));
    assert(restored.snapshotConfig().equipDelayMs == aa::kMaxEquipDelayMs);
    assert(restored.snapshotConfig().dropDelayMs == aa::kMinDropDelayMs);
    assert(restored.snapshotConfig().minDurabilityPercent == aa::kMinDurabilityPercentMin);
    assert(restored.onMenuConfigChanged("dropDelayMs", "99999"));
    assert(restored.snapshotConfig().dropDelayMs == aa::kMaxDropDelayMs);
    std::cout << "[PASS] Config persistence, Radio index encoding, clamping & ModMenu callbacks\n";
}

void testRealDeviceRegressions() {
    g_stackRawNames.clear();
    g_nowMs = 20000ULL;
    AutoArmorModule::resetRuntimeForTest();
    AutoArmorModule::setClockOverrideForTest(fakeClockMs);
    AutoArmorModule::setArmorContainerOverrideForTest(fakeArmorContainerOverride);

    FakeItemDef diamondHelm("diamond_helmet", 363);
    FakeItemDef diamondChest("diamond_chestplate", 528);
    FakeItemDef ironBoots("iron_boots", 195);
    FakeItemDef skeletonSkull("skeleton_skull", 0);

    // Regression 1A: Garbage pointer at stale legacy offset 0xAC8 must NEVER be dereferenced
    // when valid GameMode lives at 1.26.60.X's 0xA08.
    {
        FakePlayer player{};
        g_activeFakePlayer = &player;
        writeAt(player.bytes.data(), off::Player::mGameModeLegacy,
                reinterpret_cast<void*>(static_cast<std::uintptr_t>(0xDEAD0000ULL)));
        player.setSelectedSlot(0);
        setFakeStack(player.inv.slots[3], &diamondChest, "diamond_chestplate");

        AutoArmorModule mod;
        mod.enabled = true;
        mod.onMenuConfigChanged("mode", "0"); // Smart
        mod.onMenuConfigChanged("equipDelayMs", "0");

        mod.onLocalPlayerTick(player.ptr());
        assert(player.selectedSlot() == 3);
        g_nowMs += 50ULL;
        mod.onLocalPlayerTick(player.ptr());
        assert(player.gameMode.useCalls == 1);
        assert(player.selectedSlot() == 0);
        assert(fakeGetRawNameId(player.armor.slots[1].bytes.data()) == "diamond_chestplate");
    }

    // Regression 1B: Shifted GameMode offset (e.g. 0xA30 on a future patch) is discovered via
    // bounded scan with mPlayer back-pointer validation.
    {
        AutoArmorModule::resetRuntimeForTest();
        FakePlayer player{};
        g_activeFakePlayer = &player;
        writeAt(player.bytes.data(), off::Player::mGameMode, static_cast<void*>(nullptr));
        writeAt(player.bytes.data(), 0xA30, static_cast<void*>(&player.gameMode));
        player.setSelectedSlot(1);
        setFakeStack(player.inv.slots[4], &diamondHelm, "diamond_helmet");

        AutoArmorModule mod;
        mod.enabled = true;
        mod.onMenuConfigChanged("equipDelayMs", "0");

        mod.onLocalPlayerTick(player.ptr());
        assert(player.selectedSlot() == 4);
        g_nowMs += 50ULL;
        mod.onLocalPlayerTick(player.ptr());
        assert(player.gameMode.useCalls == 1);
        assert(player.selectedSlot() == 1);
        assert(fakeGetRawNameId(player.armor.slots[0].bytes.data()) == "diamond_helmet");
    }

    // Regression 1C: Invalid GameMode (mPlayer back-pointer mismatch) must NOT switch hotbar or call useItem.
    {
        AutoArmorModule::resetRuntimeForTest();
        FakePlayer player{};
        g_activeFakePlayer = &player;
        player.gameMode.ownerPlayer = nullptr;
        player.setSelectedSlot(2);
        setFakeStack(player.inv.slots[5], &ironBoots, "iron_boots");

        AutoArmorModule mod;
        mod.enabled = true;
        mod.onMenuConfigChanged("equipDelayMs", "0");

        mod.onLocalPlayerTick(player.ptr());
        assert(player.selectedSlot() == 2); // did NOT flicker hotbar!
        assert(player.gameMode.useCalls == 0);
    }

    // Regression 2 + 3A: Inventory Only works with mSimulation == nullptr (+0x88) AND populated
    // mContainers (+0x28); Crafting Table with ALL 4 armor slots EMPTY is rejected BEFORE any transfer!
    {
        AutoArmorModule::resetRuntimeForTest();
        FakePlayer player{};
        g_activeFakePlayer = &player;
        setFakeStack(player.inv.slots[14], &diamondChest, "diamond_chestplate");

        AutoArmorModule mod;
        mod.enabled = true;
        mod.onMenuConfigChanged("mode", "1"); // Inventory Only
        mod.onMenuConfigChanged("equipDelayMs", "0");

        // Crafting Table: all 4 armor slots empty, mContainers lacks "armor_items".
        FakeContainerManager tableMgr{};
        tableMgr.armor = nullptr;
        tableMgr.inv = &player.inv;
        tableMgr.pocketUi = true;
        tableMgr.populateContainersMap({
            "combined_hotbar_and_inventory_items",
            "crafting_input_items",
            "crafting_output_items",
            "cursor_items",
        });
        FakeContainerScreenController tableScreen(&tableMgr);

        g_nowMs += 100ULL;
        mod.onContainerTick(tableScreen.ptr());
        assert(tableMgr.placeOneCalls == 0 && tableMgr.takeAllCalls == 0 && tableMgr.swapCalls == 0);
        mod.onContainerLeave(tableMgr.ptr());

        // Real Player Inventory (Pocket UI): mSimulation == nullptr, mContainers HAS "armor_items",
        // AND player is wearing a non-armor skeleton_skull in helmet slot!
        setFakeStack(player.armor.slots[0], &skeletonSkull, "skeleton_skull");
        FakeContainerManager invMgr{};
        invMgr.armor = &player.armor;
        invMgr.inv = &player.inv;
        invMgr.pocketUi = true;
        invMgr.populateContainersMap({
            "armor_items",
            "combined_hotbar_and_inventory_items",
            "cursor_items",
            "offhand_items",
        });
        FakeContainerScreenController invScreen(&invMgr);

        g_nowMs += 100ULL;
        mod.onContainerTick(invScreen.ptr());
        assert(invMgr.placeOneCalls == 1);
        assert(fakeGetRawNameId(player.armor.slots[1].bytes.data()) == "diamond_chestplate");
        assert(fakeGetRawNameId(player.armor.slots[0].bytes.data()) == "skeleton_skull");
        mod.onContainerLeave(invMgr.ptr());
    }

    // Regression 3B: Fallback Crafting Table check (without populated mContainers) must NOT false-reject
    // Player Inventory when player wears a non-armor mob skull in helmet slot.
    {
        AutoArmorModule::resetRuntimeForTest();
        FakePlayer player{};
        g_activeFakePlayer = &player;
        setFakeStack(player.armor.slots[0], &skeletonSkull, "skeleton_skull");
        setFakeStack(player.inv.slots[12], &ironBoots, "iron_boots");

        AutoArmorModule mod;
        mod.enabled = true;
        mod.onMenuConfigChanged("mode", "1");
        mod.onMenuConfigChanged("equipDelayMs", "0");
        mod.onLocalPlayerTick(player.ptr()); // track player

        FakeContainerManager invMgr{};
        invMgr.armor = &player.armor;
        invMgr.inv = &player.inv;
        invMgr.pocketUi = false;
        FakeContainerScreenController invScreen(&invMgr);

        g_nowMs += 100ULL;
        mod.onContainerTick(invScreen.ptr());
        assert(invMgr.placeOneCalls == 1);
        assert(fakeGetRawNameId(player.armor.slots[3].bytes.data()) == "iron_boots");
        mod.onContainerLeave(invScreen.ptr());
    }

    // Regression 5: Stale containerDepth from a missed close event auto-recovers once
    // ContainerScreenController::tick() stops for >= 350ms, and switching InventoryOnly -> Smart
    // immediately equips pre-existing hotbar armor.
    {
        AutoArmorModule::resetRuntimeForTest();
        FakePlayer player{};
        g_activeFakePlayer = &player;
        player.setSelectedSlot(0);

        AutoArmorModule mod;
        mod.enabled = true;
        mod.onMenuConfigChanged("mode", "1"); // Inventory Only
        mod.onMenuConfigChanged("equipDelayMs", "0");

        FakeContainerManager mgr{};
        mgr.armor = &player.armor;
        mgr.inv = &player.inv;
        FakeContainerScreenController screen(&mgr);

        // Simulate duplicate Open + tick on an empty inventory WITHOUT ever receiving Close/Leave!
        mod.onScreenState(true, true, screen.ptr());
        mod.onScreenState(true, true, screen.ptr());
        mod.onContainerTick(screen.ptr());
        assert(mod.isContainerOpen());

        // Player now has armor sitting in hotbar slot 6, switches mode to Smart, and 400ms passes
        // after container ticks stopped -> stale containerDepth auto-recovers and hotbar equips!
        setFakeStack(player.inv.slots[6], &diamondHelm, "diamond_helmet");
        mod.onMenuConfigChanged("mode", "0");
        g_nowMs += 400ULL;
        assert(!mod.isContainerOpen());

        mod.onLocalPlayerTick(player.ptr());
        assert(player.selectedSlot() == 6);
        g_nowMs += 50ULL;
        mod.onLocalPlayerTick(player.ptr());
        assert(player.gameMode.useCalls == 1);
        assert(player.selectedSlot() == 0);
        assert(fakeGetRawNameId(player.armor.slots[0].bytes.data()) == "diamond_helmet");
    }

    g_activeFakePlayer = nullptr;
    std::cout << "[PASS] Real-device regressions (GameMode @ 0xA08, mSimulation==null, Crafting Table mContainers, mob skull, stale screen recovery)\n";
}

// ---------------------------------------------------------------------------
// Clean Up Armor on a real storage screen
// ---------------------------------------------------------------------------
// Regression: Clean Up moved armor into a hopper but never into a chest.
// onContainerTick used to run the manager-class check first, and that check
// only admits CraftingContainerManagerController and the base class -- its own
// comment lists "Chest" among the things it throws away. A hopper happens to
// use the base class, so it slipped through; a chest has its own subclass and
// was rejected and cached before the Clean Up branch was ever reached.
//
// The host tests never caught it because they leave the fake vtable registry
// empty, which resolves both destructors to 0 and disables the check. This
// case registers two distinct destructors so the check is live, exactly as it
// is on a device.

void testCleanUpReachesAChestNotJustAHopper() {
    // Two different classes, so `s_craftingManagerDtor != s_baseManagerDtor`
    // holds and the manager-class check actually runs.
    auto craftingDtor = reinterpret_cast<std::uintptr_t>(&g_dtorMarkerCrafting);
    auto baseDtor = reinterpret_cast<std::uintptr_t>(&g_dtorMarkerBase);
    pl::memory::setFakeVtableFunction("34CraftingContainerManagerController", 0, craftingDtor);
    pl::memory::setFakeVtableFunction("26ContainerManagerController", 0, baseDtor);

    // Builds a storage screen holding one empty grid of `slots` cells, with a
    // diamond chestplate sitting in the player's inventory and netherite worn.
    FakeItemDef netheriteChest("netherite_chestplate", 592);
    FakeItemDef diamondChest("diamond_chestplate", 528);

    struct Scene {
        FakePlayer player{};
        FakeFillingContainer grid;
        FakeContainerManager mgr{};
        explicit Scene(std::size_t slots) : grid(slots) {}
    };

    // The Clean Up path reads the worn set from the player, not from the
    // screen -- a storage screen has no armor_items to read it from.
    AutoArmorModule::setArmorContainerOverrideForTest(&fakeArmorContainerOverride);

    auto run = [&](std::size_t gridSlots, void* managerDtor, bool cleanUp) {
        AutoArmorModule::resetRuntimeForTest();
        AutoArmorModule::setClockOverrideForTest(&fakeClockMs);
        AutoArmorModule::setArmorContainerOverrideForTest(&fakeArmorContainerOverride);
        g_nbtTrees.clear();
        g_stackRawNames.clear();
        bedrocktools::sdk::armorledger::clearSession();

        auto scene = std::unique_ptr<Scene>(new Scene(gridSlots));
        g_activeFakePlayer = &scene->player;
        setFakeStack(scene->player.armor.slots[1], &netheriteChest, "netherite_chestplate");
        setFakeStack(scene->player.inv.slots[20], &diamondChest, "diamond_chestplate");
        // Only armor that arrived this visit may be given away.
        bedrocktools::sdk::armorledger::recordArrived("diamond_chestplate", 0);

        // A storage screen: no armor_items, but a container grid and the
        // player's own slots.
        scene->mgr.armor = nullptr;
        scene->mgr.inv = &scene->player.inv;
        scene->mgr.container = &scene->grid;
        scene->mgr.pocketUi = true;
        scene->mgr.vtable[0] = managerDtor;
        scene->mgr.populateContainersMap({
            "container_items",
            "combined_hotbar_and_inventory_items",
            "cursor_items",
        });
        FakeContainerScreenController screen(&scene->mgr);

        AutoArmorModule mod;
        mod.enabled = true;
        mod.onMenuConfigChanged("equipDelayMs", "0");
        mod.onMenuConfigChanged("cleanUpArmor", cleanUp ? "true" : "false");
        // Every check below is about a piece being handed to the container.

        // The tick path reads the worn set from the player, which the equip
        // path tracks; prime it the way a real session does.
        g_nowMs += 100ULL;
        mod.onLocalPlayerTick(scene->player.ptr());
        // The first container tick only records what the player already had;
        // the ledger entry above is what puts this piece in scope on the next.
        for (int tick = 0; tick < 3; ++tick) {
            g_nowMs += 100ULL;
            mod.onContainerTick(screen.ptr());
        }

        const std::string moved = fakeGetRawNameId(scene->grid.slots[0].bytes.data());
        const std::uint64_t disposed = mod.disposeCount();
        mod.onContainerLeave(scene->mgr.ptr());
        g_activeFakePlayer = nullptr;
        return std::pair<std::string, std::uint64_t>{moved, disposed};
    };

    // A hopper: 5 slots, base ContainerManagerController. This already worked.
    {
        const auto [moved, disposed] = run(5, reinterpret_cast<void*>(baseDtor), true);
        assert(moved == "diamond_chestplate");
        assert(disposed == 1);
    }

    // A chest: 27 slots and its own manager subclass, so its destructor
    // matches neither of the two the check admits. This is the reported bug.
    {
        const auto [moved, disposed] = run(27, &g_dtorMarkerChest, true);
        assert(moved == "diamond_chestplate");
        assert(disposed == 1);
    }

    // A double chest, to make sure nothing assumes a single-grid size.
    {
        const auto [moved, disposed] = run(54, &g_dtorMarkerChest, true);
        assert(moved == "diamond_chestplate");
        assert(disposed == 1);
    }

    // And with the rule off, an unfamiliar manager is still left completely
    // alone -- the class check keeps doing its job for the equip path.
    {
        const auto [moved, disposed] = run(27, &g_dtorMarkerChest, false);
        assert(moved.empty());
        assert(disposed == 0);
    }

    // A container whose every slot is occupied keeps the piece: an empty slot
    // and a slot that does not exist answer with the same shared empty stack,
    // so "I found no proven free slot" must mean keep, never guess a slot.
    {
        AutoArmorModule::resetRuntimeForTest();
        AutoArmorModule::setClockOverrideForTest(&fakeClockMs);
        AutoArmorModule::setArmorContainerOverrideForTest(&fakeArmorContainerOverride);
        g_nbtTrees.clear();
        g_stackRawNames.clear();
        bedrocktools::sdk::armorledger::clearSession();

        auto scene = std::unique_ptr<Scene>(new Scene(5));
        g_activeFakePlayer = &scene->player;
        setFakeStack(scene->player.armor.slots[1], &netheriteChest, "netherite_chestplate");
        setFakeStack(scene->player.inv.slots[20], &diamondChest, "diamond_chestplate");
        bedrocktools::sdk::armorledger::recordArrived("diamond_chestplate", 0);
        for (auto& cell : scene->grid.slots) {
            setFakeStack(cell, &diamondChest, "diamond_chestplate");
        }

        scene->mgr.armor = nullptr;
        scene->mgr.inv = &scene->player.inv;
        scene->mgr.container = &scene->grid;
        scene->mgr.pocketUi = true;
        scene->mgr.vtable[0] = &g_dtorMarkerChest;
        scene->mgr.populateContainersMap({
            "container_items",
            "combined_hotbar_and_inventory_items",
            "cursor_items",
        });
        FakeContainerScreenController screen(&scene->mgr);

        AutoArmorModule mod;
        mod.enabled = true;
        mod.onMenuConfigChanged("equipDelayMs", "0");
        mod.onMenuConfigChanged("cleanUpArmor", "true");
        // These checks are about handing the piece back to a container.

        g_nowMs += 100ULL;
        mod.onLocalPlayerTick(scene->player.ptr());
        for (int tick = 0; tick < 3; ++tick) {
            g_nowMs += 100ULL;
            mod.onContainerTick(screen.ptr());
        }

        assert(mod.disposeCount() == 0);
        assert(scene->mgr.placeOneCalls == 0);
        // The piece is still the player's.
        assert(fakeGetRawNameId(scene->player.inv.slots[20].bytes.data()) == "diamond_chestplate");
        mod.onContainerLeave(scene->mgr.ptr());
        g_activeFakePlayer = nullptr;
    }

    pl::memory::clearFakeVtableFunctions();
    std::cout << "[PASS] Clean Up reaches a chest, not just a hopper\n";
}

// ---------------------------------------------------------------------------
// Scope: armor that arrived during the visit
// ---------------------------------------------------------------------------
// Reported: Clean Up handed back the piece an upgrade had taken off, but never
// the armor the player had looted and never worn.
//
// Cause: scope was decided purely from the shared ArmorLedger, and Chest
// Stealer ships as its own .so. Each library links its own copy of those
// globals, so Chest Stealer's recordArrived() landed in a registry this module
// cannot see. The only entries Auto Armor ever found were the ones it wrote
// itself -- the piece displaced by an upgrade -- which is exactly the half
// that worked.
//
// Auto Armor now answers the question on its own, by comparing the inventory
// against what the player already had when the screen opened. These cases run
// with the ledger deliberately empty, the way it really is on a device.

void testArrivedDuringVisitIsInScopeWithoutTheLedger() {
    FakeItemDef netheriteChest("netherite_chestplate", 592);
    FakeItemDef diamondChest("diamond_chestplate", 528);
    FakeItemDef ironChest("iron_chestplate", 240);
    FakeItemDef cobblestone("cobblestone", 0);

    struct Scene {
        FakePlayer player{};
        FakeFillingContainer grid;
        FakeContainerManager mgr{};
        explicit Scene(std::size_t slots) : grid(slots) {}
    };

    auto newScene = [&](Scene& scene) {
        AutoArmorModule::setClockOverrideForTest(&fakeClockMs);
        AutoArmorModule::setArmorContainerOverrideForTest(&fakeArmorContainerOverride);
        scene.mgr.armor = nullptr;
        scene.mgr.inv = &scene.player.inv;
        scene.mgr.container = &scene.grid;
        scene.mgr.pocketUi = true;
        scene.mgr.populateContainersMap({
            "container_items",
            "combined_hotbar_and_inventory_items",
            "cursor_items",
        });
    };

    // 1. Armor the player walked in with is never given away, however badly it
    //    loses -- and the ledger stays empty throughout.
    {
        AutoArmorModule::resetRuntimeForTest();
        bedrocktools::sdk::armorledger::clearSession();
        g_nbtTrees.clear();
        g_stackRawNames.clear();

        auto scene = std::unique_ptr<Scene>(new Scene(27));
        g_activeFakePlayer = &scene->player;
        newScene(*scene);
        setFakeStack(scene->player.armor.slots[1], &netheriteChest, "netherite_chestplate");
        setFakeStack(scene->player.inv.slots[20], &ironChest, "iron_chestplate");
        FakeContainerScreenController screen(&scene->mgr);

        AutoArmorModule mod;
        mod.enabled = true;
        mod.onMenuConfigChanged("equipDelayMs", "0");
        mod.onMenuConfigChanged("cleanUpArmor", "true");
        // These checks are about handing the piece back to a container.

        g_nowMs += 100ULL;
        mod.onLocalPlayerTick(scene->player.ptr());
        for (int tick = 0; tick < 4; ++tick) {
            g_nowMs += 100ULL;
            mod.onContainerTick(screen.ptr());
        }
        assert(mod.disposeCount() == 0);
        assert(fakeGetRawNameId(scene->player.inv.slots[20].bytes.data()) == "iron_chestplate");
        mod.onContainerLeave(scene->mgr.ptr());
        g_activeFakePlayer = nullptr;
    }

    // 2. The reported case: armor that lands in the inventory after the screen
    //    opened is handed back, with nothing ever recorded in the ledger.
    {
        AutoArmorModule::resetRuntimeForTest();
        bedrocktools::sdk::armorledger::clearSession();
        g_nbtTrees.clear();
        g_stackRawNames.clear();

        auto scene = std::unique_ptr<Scene>(new Scene(27));
        g_activeFakePlayer = &scene->player;
        newScene(*scene);
        setFakeStack(scene->player.armor.slots[1], &netheriteChest, "netherite_chestplate");
        // A chest with something in it: this is a player who walked up with an
        // empty inventory and is looting.
        setFakeStack(scene->grid.slots[3], &cobblestone, "cobblestone");
        FakeContainerScreenController screen(&scene->mgr);

        AutoArmorModule mod;
        mod.enabled = true;
        mod.onMenuConfigChanged("equipDelayMs", "0");
        mod.onMenuConfigChanged("cleanUpArmor", "true");

        // First tick: the baseline. The inventory holds no armor yet.
        g_nowMs += 100ULL;
        mod.onLocalPlayerTick(scene->player.ptr());
        g_nowMs += 100ULL;
        mod.onContainerTick(screen.ptr());
        assert(mod.disposeCount() == 0);

        // Chest Stealer drops a weaker chestplate in. Nothing tells Auto Armor
        // where it came from -- the ledger is another library's and is empty.
        setFakeStack(scene->player.inv.slots[20], &diamondChest, "diamond_chestplate");
        assert(!bedrocktools::sdk::armorledger::arrivedThisSession("diamond_chestplate", 0));

        g_nowMs += 100ULL;
        mod.onContainerTick(screen.ptr());
        assert(mod.disposeCount() == 1);
        assert(fakeGetRawNameId(scene->grid.slots[0].bytes.data()) == "diamond_chestplate");
        assert(fakeGetRawNameId(scene->player.inv.slots[20].bytes.data()).empty());

        // And if it comes straight back, it is the player's again: handing it
        // over a second time is the loop the two modules would otherwise run.
        setFakeStack(scene->player.inv.slots[20], &diamondChest, "diamond_chestplate");
        for (int tick = 0; tick < 3; ++tick) {
            g_nowMs += 100ULL;
            mod.onContainerTick(screen.ptr());
        }
        assert(mod.disposeCount() == 1);
        assert(fakeGetRawNameId(scene->player.inv.slots[20].bytes.data()) == "diamond_chestplate");

        mod.onContainerLeave(scene->mgr.ptr());
        g_activeFakePlayer = nullptr;
    }

    // 3. Duplicates: the copies the player brought stay theirs, only the
    //    surplus is in scope.
    {
        AutoArmorModule::resetRuntimeForTest();
        bedrocktools::sdk::armorledger::clearSession();
        g_nbtTrees.clear();
        g_stackRawNames.clear();

        auto scene = std::unique_ptr<Scene>(new Scene(27));
        g_activeFakePlayer = &scene->player;
        newScene(*scene);
        setFakeStack(scene->player.armor.slots[1], &netheriteChest, "netherite_chestplate");
        setFakeStack(scene->player.inv.slots[10], &diamondChest, "diamond_chestplate");
        setFakeStack(scene->player.inv.slots[11], &diamondChest, "diamond_chestplate");
        FakeContainerScreenController screen(&scene->mgr);

        AutoArmorModule mod;
        mod.enabled = true;
        mod.onMenuConfigChanged("equipDelayMs", "0");
        mod.onMenuConfigChanged("cleanUpArmor", "true");
        // These checks are about handing the piece back to a container.

        g_nowMs += 100ULL;
        mod.onLocalPlayerTick(scene->player.ptr());
        g_nowMs += 100ULL;
        mod.onContainerTick(screen.ptr());   // baseline: two diamond chestplates

        // A third one arrives.
        setFakeStack(scene->player.inv.slots[12], &diamondChest, "diamond_chestplate");
        for (int tick = 0; tick < 5; ++tick) {
            g_nowMs += 100ULL;
            mod.onContainerTick(screen.ptr());
        }
        // Exactly one given back; the player keeps the two they came with.
        assert(mod.disposeCount() == 1);
        int left = 0;
        for (std::size_t slot = 10; slot <= 12; ++slot) {
            if (fakeGetRawNameId(scene->player.inv.slots[slot].bytes.data()) ==
                "diamond_chestplate") {
                ++left;
            }
        }
        assert(left == 2);

        mod.onContainerLeave(scene->mgr.ptr());
        g_activeFakePlayer = nullptr;
    }

    std::cout << "[PASS] Clean Up scopes by what arrived this visit, with no ledger help\n";
}

// Clean Up's one and only destination is the open container. Turning the ground
// drop on as well must not change that: the two features are separate, so a
// storage screen never drops a piece.
void testCleanUpHandsToTheContainerAndNeverDrops() {
    registerFakeManagerVtable();

    FakeItemDef netheriteChest("netherite_chestplate", 592);
    FakeItemDef ironChest("iron_chestplate", 240);

    AutoArmorModule::resetRuntimeForTest();
    AutoArmorModule::setClockOverrideForTest(&fakeClockMs);
    AutoArmorModule::setArmorContainerOverrideForTest(&fakeArmorContainerOverride);
    g_nbtTrees.clear();
    g_stackRawNames.clear();
    bedrocktools::sdk::armorledger::clearSession();

    FakePlayer player{};
    g_activeFakePlayer = &player;
    FakeFillingContainer grid(27);
    FakeContainerManager mgr{};
    mgr.armor = nullptr;  // a storage screen has no armor_items
    mgr.inv = &player.inv;
    mgr.container = &grid;
    mgr.pocketUi = true;
    mgr.populateContainersMap({
        "container_items",
        "combined_hotbar_and_inventory_items",
        "cursor_items",
    });
    FakeContainerScreenController screen(&mgr);

    setFakeStack(player.armor.slots[1], &netheriteChest, "netherite_chestplate");
    setFakeStack(player.inv.slots[20], &ironChest, "iron_chestplate");
    bedrocktools::sdk::armorledger::recordArrived("iron_chestplate", 0);

    AutoArmorModule mod;
    mod.enabled = true;
    mod.onMenuConfigChanged("equipDelayMs", "0");
    mod.onMenuConfigChanged("cleanUpArmor", "true");
    // The ground drop is on as well, to prove it plays no part on this screen.
    // The scope stays at its default so the first tick is only the baseline.
    mod.onMenuConfigChanged("dropArmorOnGround", "true");
    mod.onLocalPlayerTick(player.ptr());

    // Tick 1 is the baseline: nothing has arrived yet, so nothing goes.
    mod.onContainerTick(screen.ptr());
    assert(mgr.dropCalls == 0);
    assert(mgr.placeOneCalls == 0);

    g_nowMs += 100ULL;
    mod.onContainerTick(screen.ptr());

    // The beaten chestplate goes into the container, which is the only thing
    // Clean Up does. It is never thrown on the ground - that is the other
    // feature's job, and it does not run on a storage screen at all.
    assert(mod.disposeCount() == 1);
    assert(mgr.placeOneCalls == 1);
    assert(mgr.dropCalls == 0);
    assert(fakeGetRawNameId(player.inv.slots[20].bytes.data()).empty());

    // Nothing else happens on the following ticks.
    for (int tick = 0; tick < 4; ++tick) {
        g_nowMs += 100ULL;
        mod.onContainerTick(screen.ptr());
    }
    assert(mod.disposeCount() == 1);
    assert(mgr.dropCalls == 0);

    g_activeFakePlayer = nullptr;
    std::cout << "[PASS] Clean Up hands the piece to the container and never drops it\n";
}

// A stripped library still drops.
//
// This is the device case. On the shipped library the C++ symbols are gone, so
// every RTTI lookup the guard used to depend on returns 0, and the old guard
// refused *every* screen - the drop never happened once, while the base-class
// fake in the tests resolved itself and always passed. The module's own calls
// are the witness now: the map, the grid and armor_items all answered through
// this table, so slot 23 is handleDrop on it too.
void testGroundDropWorksWithoutRttiSymbols() {
    registerFakeManagerVtable();

    FakeItemDef netheriteChest("netherite_chestplate", 592);
    FakeItemDef ironChest("iron_chestplate", 240);

    AutoArmorModule::resetRuntimeForTest();
    AutoArmorModule::setClockOverrideForTest(&fakeClockMs);
    AutoArmorModule::setArmorContainerOverrideForTest(&fakeArmorContainerOverride);
    g_nbtTrees.clear();
    g_stackRawNames.clear();
    bedrocktools::sdk::armorledger::clearSession();

    FakePlayer player{};
    g_activeFakePlayer = &player;
    FakeContainerManager mgr{};
    mgr.armor = &player.armor;
    mgr.inv = &player.inv;
    mgr.pocketUi = true;
    mgr.populateContainersMap({
        "armor_items",
        "combined_hotbar_and_inventory_items",
        "cursor_items",
    });
    FakeContainerScreenController screen(&mgr);

    setFakeStack(player.armor.slots[1], &netheriteChest, "netherite_chestplate");
    setFakeStack(player.inv.slots[20], &ironChest, "iron_chestplate");

    AutoArmorModule mod;
    mod.enabled = true;
    mod.onMenuConfigChanged("equipDelayMs", "0");
    mod.onMenuConfigChanged("dropArmorOnGround", "true");
    mod.onLocalPlayerTick(player.ptr());

    // 0 is how the lookup reports "symbol unavailable", which is every lookup on
    // a stripped build.
    pl::memory::clearFakeVtableFunctions();
    AutoArmorModule::resetRuntimeForTest();
    mod.onLocalPlayerTick(player.ptr());
    mod.onContainerTick(screen.ptr());

    assert(mod.disposeCount() == 1);
    assert(mgr.dropCalls == 1);
    assert(mgr.lastDroppedIndex == 20);
    assert(fakeGetRawNameId(player.inv.slots[20].bytes.data()).empty());

    g_activeFakePlayer = nullptr;
    std::cout << "[PASS] A stripped build still drops (no RTTI symbols)\n";
}

// A table that has no drop transfer is still refused: the slot repeating one of
// the transfers the module already called means slot 23 is not handleDrop there.
void testGroundDropRefusesATableWithoutADropSlot() {
    FakeItemDef netheriteChest("netherite_chestplate", 592);
    FakeItemDef ironChest("iron_chestplate", 240);

    AutoArmorModule::resetRuntimeForTest();
    AutoArmorModule::setClockOverrideForTest(&fakeClockMs);
    AutoArmorModule::setArmorContainerOverrideForTest(&fakeArmorContainerOverride);
    g_nbtTrees.clear();
    g_stackRawNames.clear();
    bedrocktools::sdk::armorledger::clearSession();

    FakePlayer player{};
    g_activeFakePlayer = &player;
    FakeContainerManager mgr{};
    mgr.armor = &player.armor;
    mgr.inv = &player.inv;
    mgr.pocketUi = true;
    mgr.populateContainersMap({
        "armor_items",
        "combined_hotbar_and_inventory_items",
        "cursor_items",
    });
    FakeContainerScreenController screen(&mgr);

    setFakeStack(player.armor.slots[1], &netheriteChest, "netherite_chestplate");
    setFakeStack(player.inv.slots[20], &ironChest, "iron_chestplate");

    AutoArmorModule mod;
    mod.enabled = true;
    mod.onMenuConfigChanged("equipDelayMs", "0");
    mod.onMenuConfigChanged("dropArmorOnGround", "true");
    mod.onLocalPlayerTick(player.ptr());

    // The drop slot now points at placeOne: a table whose 23rd function is a
    // transfer the module has already called is not this layout.
    mgr.vtable[off::VTable::ContainerManagerControllerHandleDrop] =
        reinterpret_cast<void*>(&FakeContainerManager::handlePlaceOne);
    pl::memory::clearFakeVtableFunctions();
    AutoArmorModule::resetRuntimeForTest();
    mod.onLocalPlayerTick(player.ptr());
    mod.onContainerTick(screen.ptr());
    g_nowMs += 100ULL;
    mod.onContainerTick(screen.ptr());

    assert(mod.disposeCount() == 0);
    assert(mgr.dropCalls == 0);
    assert(fakeGetRawNameId(player.inv.slots[20].bytes.data()) == "iron_chestplate");

    g_activeFakePlayer = nullptr;
    std::cout << "[PASS] A table with no drop slot refuses the drop\n";
}

// The player's inventory screen does not have to be served by the base class.
//
// A subclass that overrides a transfer slot must drop exactly like the base
// class does: the layout is what matters, not who implements each neighbour.
void testGroundDropAcceptsASubclassManager() {
    registerFakeManagerVtable();

    FakeItemDef netheriteChest("netherite_chestplate", 592);
    FakeItemDef ironChest("iron_chestplate", 240);

    AutoArmorModule::resetRuntimeForTest();
    AutoArmorModule::setClockOverrideForTest(&fakeClockMs);
    AutoArmorModule::setArmorContainerOverrideForTest(&fakeArmorContainerOverride);
    g_nbtTrees.clear();
    g_stackRawNames.clear();
    bedrocktools::sdk::armorledger::clearSession();

    FakePlayer player{};
    g_activeFakePlayer = &player;
    FakeContainerManager mgr{};
    mgr.overrideSwapsWithADifferentFunction = true;
    mgr.overridePlaceOneWithADifferentFunction = true;
    mgr.overrideDropWithADifferentFunction = true;
    mgr.buildVtable();
    mgr.armor = &player.armor;
    mgr.inv = &player.inv;
    mgr.pocketUi = true;
    mgr.populateContainersMap({
        "armor_items",
        "combined_hotbar_and_inventory_items",
        "cursor_items",
    });
    FakeContainerScreenController screen(&mgr);

    setFakeStack(player.armor.slots[1], &netheriteChest, "netherite_chestplate");
    setFakeStack(player.inv.slots[20], &ironChest, "iron_chestplate");

    AutoArmorModule mod;
    mod.enabled = true;
    mod.onMenuConfigChanged("equipDelayMs", "0");
    mod.onMenuConfigChanged("dropArmorOnGround", "true");
    mod.onLocalPlayerTick(player.ptr());

    mod.onContainerTick(screen.ptr());

    assert(mod.disposeCount() == 1);
    // The dispatch must call the subclass override, not the base implementation.
    // registerFakeManagerVtable deliberately knows only the base transfers; a
    // build that still compares live slots with base symbols rejects this case.
    assert(mgr.dropCalls == 0);
    assert(mgr.subclassDropCalls == 1);
    assert(mgr.lastDropAmount.tag == 0);
    assert(mgr.lastDropAmount.value == INT32_MAX);
    assert(mgr.lastDropAmount.hasLimit == 0);

    g_activeFakePlayer = nullptr;
    std::cout << "[PASS] A subclass manager drops exactly like the base class\n";
}

// A helmet in the inventory is equipped over a non-armor head item before
// dropping starts. The displaced skull is not wearable armor, so it is kept.
void testOwnInventoryDropEquipsArmorOverANonArmorPiece() {
    registerFakeManagerVtable();

    FakeItemDef skeletonSkull("skeleton_skull", 0);
    FakeItemDef ironHelmet("iron_helmet", 165);
    FakeItemDef netheriteChest("netherite_chestplate", 592);

    AutoArmorModule::resetRuntimeForTest();
    AutoArmorModule::setClockOverrideForTest(&fakeClockMs);
    AutoArmorModule::setArmorContainerOverrideForTest(&fakeArmorContainerOverride);
    g_nbtTrees.clear();
    g_stackRawNames.clear();
    bedrocktools::sdk::armorledger::clearSession();

    FakePlayer player{};
    g_activeFakePlayer = &player;
    FakeContainerManager mgr{};
    mgr.armor = &player.armor;
    mgr.inv = &player.inv;
    mgr.pocketUi = true;
    mgr.populateContainersMap({
        "armor_items",
        "combined_hotbar_and_inventory_items",
        "cursor_items",
    });
    FakeContainerScreenController screen(&mgr);

    // The head holds a skull; the chest holds real armour. The helmet is an
    // upgrade for the head slot, not a drop candidate.
    setFakeStack(player.armor.slots[0], &skeletonSkull, "skeleton_skull");
    setFakeStack(player.armor.slots[1], &netheriteChest, "netherite_chestplate");
    setFakeStack(player.inv.slots[20], &ironHelmet, "iron_helmet");

    AutoArmorModule mod;
    mod.enabled = true;
    mod.onMenuConfigChanged("equipDelayMs", "0");
    mod.onMenuConfigChanged("dropArmorOnGround", "true");
    mod.onLocalPlayerTick(player.ptr());

    mod.onContainerTick(screen.ptr());
    assert(mod.equipCount() == 1);
    assert(mod.disposeCount() == 0);
    assert(mgr.placeOneCalls == 1);
    assert(mgr.dropCalls == 0);
    assert(fakeGetRawNameId(player.armor.slots[0].bytes.data()) == "iron_helmet");
    assert(fakeGetRawNameId(player.inv.slots[20].bytes.data()) == "skeleton_skull");

    // The displaced skull is not wearable armor and is never discarded.
    g_nowMs += 100ULL;
    mod.onContainerTick(screen.ptr());
    assert(mod.disposeCount() == 0);
    assert(mgr.dropCalls == 0);
    assert(fakeGetRawNameId(player.inv.slots[20].bytes.data()) == "skeleton_skull");

    g_activeFakePlayer = nullptr;
    std::cout << "[PASS] Ground drop equips armor over a non-armor piece first\n";
}

// The player's own inventory screen: once no upgrade remains, Drop puts weaker
// and equal pieces on the ground, using the game's own drop transfer.
void testGroundDropFromOwnInventoryScreen() {
    registerFakeManagerVtable();

    FakeItemDef netheriteChest("netherite_chestplate", 592);
    FakeItemDef ironChest("iron_chestplate", 240);
    FakeItemDef diamondBoots("diamond_boots", 429);
    FakeItemDef leatherBoots("leather_boots", 65);

    AutoArmorModule::resetRuntimeForTest();
    AutoArmorModule::setClockOverrideForTest(&fakeClockMs);
    AutoArmorModule::setArmorContainerOverrideForTest(&fakeArmorContainerOverride);
    g_nbtTrees.clear();
    g_stackRawNames.clear();
    bedrocktools::sdk::armorledger::clearSession();

    FakePlayer player{};
    g_activeFakePlayer = &player;
    FakeContainerManager mgr{};
    mgr.armor = &player.armor;  // the inventory screen owns the armor slots
    mgr.inv = &player.inv;
    mgr.pocketUi = true;
    mgr.populateContainersMap({
        "armor_items",
        "combined_hotbar_and_inventory_items",
        "cursor_items",
    });
    FakeContainerScreenController screen(&mgr);

    // Both armor slots the spares belong to are filled with something better,
    // so neither spare is a piece the equip path wants.
    setFakeStack(player.armor.slots[1], &netheriteChest, "netherite_chestplate");
    setFakeStack(player.armor.slots[3], &diamondBoots, "diamond_boots");
    setFakeStack(player.inv.slots[20], &ironChest, "iron_chestplate");
    setFakeStack(player.inv.slots[21], &leatherBoots, "leather_boots");
    // A second chestplate as good as the one being worn: not a "clear loss" at
    // all, and still a leftover this rule is meant to take.
    setFakeStack(player.inv.slots[22], &netheriteChest, "netherite_chestplate");

    AutoArmorModule mod;
    mod.enabled = true;
    mod.onMenuConfigChanged("equipDelayMs", "0");
    // The ground drop is its own toggle. Clean Up is deliberately left off and
    // the target radio is never touched, so this covers the configuration the
    // user asked for: the drop works on its own.
    mod.onMenuConfigChanged("dropArmorOnGround", "true");
    mod.onLocalPlayerTick(player.ptr());

    // This screen is not a container visit, so there is no baseline tick: the
    // first tick already acts, and it acts without any ledger entry.
    mod.onContainerTick(screen.ptr());
    assert(mod.disposeCount() == 1);
    assert(mgr.dropCalls == 1);
    assert(mgr.lastDroppedCollection == "combined_hotbar_and_inventory_items");
    assert(mgr.lastDropAmount.tag == kTransferTagRequestAmount);
    assert(mgr.lastDropAmount.value == std::numeric_limits<std::int32_t>::max());
    assert(mgr.lastDropAmount.hasLimit == 0);

    // The weakest spare went first: the leather boots, which lose badly to the
    // diamond ones already worn.
    assert(mgr.lastDroppedIndex == 21);
    assert(fakeGetRawNameId(player.inv.slots[21].bytes.data()).empty());

    // The next tick takes the chestplate, which loses to the worn one. The
    // piece that IS worn is never touched.
    g_nowMs += 100ULL;
    mod.onContainerTick(screen.ptr());
    assert(mod.disposeCount() == 2);
    assert(fakeGetRawNameId(player.inv.slots[20].bytes.data()).empty());
    assert(fakeGetRawNameId(player.armor.slots[1].bytes.data()) == "netherite_chestplate");

    // The spare as good as the worn set is still a leftover, so it goes too -
    // this rule does not ask whether a piece is a clear loss. The worn piece
    // itself is never touched.
    g_nowMs += 100ULL;
    mod.onContainerTick(screen.ptr());
    assert(mod.disposeCount() == 3);
    assert(mgr.dropCalls == 3);
    assert(fakeGetRawNameId(player.inv.slots[22].bytes.data()).empty());
    assert(fakeGetRawNameId(player.armor.slots[1].bytes.data()) == "netherite_chestplate");

    // And then there is nothing left to give away.
    for (int tick = 0; tick < 3; ++tick) {
        g_nowMs += 100ULL;
        mod.onContainerTick(screen.ptr());
    }
    assert(mod.disposeCount() == 3);
    assert(mgr.dropCalls == 3);

    g_activeFakePlayer = nullptr;
    std::cout << "[PASS] The inventory screen drop takes weaker and equal pieces\n";
}

// The requested order: equip the strongest set first, then discard only pieces
// that are weaker than or equal to the newly worn set.
void testGroundDropEquipsStrongestBeforeDroppingWeakerOrEqual() {
    registerFakeManagerVtable();

    FakeItemDef ironChest("iron_chestplate", 240);
    FakeItemDef leatherChest("leather_chestplate", 81);
    FakeItemDef netheriteChest("netherite_chestplate", 592);

    AutoArmorModule::resetRuntimeForTest();
    AutoArmorModule::setClockOverrideForTest(&fakeClockMs);
    AutoArmorModule::setArmorContainerOverrideForTest(&fakeArmorContainerOverride);
    g_nbtTrees.clear();
    g_stackRawNames.clear();
    bedrocktools::sdk::armorledger::clearSession();

    FakePlayer player{};
    g_activeFakePlayer = &player;
    FakeContainerManager mgr{};
    mgr.armor = &player.armor;
    mgr.inv = &player.inv;
    mgr.pocketUi = true;
    mgr.populateContainersMap({
        "armor_items",
        "combined_hotbar_and_inventory_items",
        "cursor_items",
    });
    FakeContainerScreenController screen(&mgr);

    setFakeStack(player.armor.slots[1], &ironChest, "iron_chestplate");
    setFakeStack(player.inv.slots[20], &netheriteChest, "netherite_chestplate");
    setFakeStack(player.inv.slots[22], &leatherChest, "leather_chestplate");
    setFakeStack(player.inv.slots[23], &netheriteChest, "netherite_chestplate");

    AutoArmorModule mod;
    mod.enabled = true;
    mod.onMenuConfigChanged("equipDelayMs", "0");
    mod.onMenuConfigChanged("dropArmorOnGround", "true");
    mod.onLocalPlayerTick(player.ptr());

    // Tick 1: netherite replaces iron. Nothing is dropped while an upgrade is
    // pending, and the displaced iron stays in the inventory for now.
    mod.onContainerTick(screen.ptr());
    assert(mod.equipCount() == 1);
    assert(mod.disposeCount() == 0);
    assert(mgr.swapCalls == 1);
    assert(mgr.dropCalls == 0);
    assert(fakeGetRawNameId(player.armor.slots[1].bytes.data()) == "netherite_chestplate");
    assert(fakeGetRawNameId(player.inv.slots[20].bytes.data()) == "iron_chestplate");

    // Tick 2: the weakest leftover goes first.
    g_nowMs += 100ULL;
    mod.onContainerTick(screen.ptr());
    assert(mgr.lastDroppedIndex == 22);
    assert(fakeGetRawNameId(player.inv.slots[22].bytes.data()).empty());

    // Tick 3: the displaced iron is weaker than the newly worn netherite.
    g_nowMs += 100ULL;
    mod.onContainerTick(screen.ptr());
    assert(mgr.lastDroppedIndex == 20);
    assert(fakeGetRawNameId(player.inv.slots[20].bytes.data()).empty());

    // Tick 4: an equal duplicate is also dropped, but the worn piece stays.
    g_nowMs += 100ULL;
    mod.onContainerTick(screen.ptr());
    assert(mgr.lastDroppedIndex == 23);
    assert(fakeGetRawNameId(player.inv.slots[23].bytes.data()).empty());
    assert(fakeGetRawNameId(player.armor.slots[1].bytes.data()) == "netherite_chestplate");
    assert(mod.disposeCount() == 3);

    g_activeFakePlayer = nullptr;
    std::cout << "[PASS] Ground drop equips strongest first, then drops weaker or equal armor\n";
}

// Drop pacing is configurable and independent of the equip delay.
void testGroundDropDelayControlsPacing() {
    registerFakeManagerVtable();

    FakeItemDef netheriteChest("netherite_chestplate", 592);
    FakeItemDef diamondChest("diamond_chestplate", 429);
    FakeItemDef ironChest("iron_chestplate", 240);
    FakeItemDef leatherChest("leather_chestplate", 81);

    AutoArmorModule::resetRuntimeForTest();
    AutoArmorModule::setClockOverrideForTest(&fakeClockMs);
    AutoArmorModule::setArmorContainerOverrideForTest(&fakeArmorContainerOverride);
    g_nbtTrees.clear();
    g_stackRawNames.clear();
    bedrocktools::sdk::armorledger::clearSession();

    FakePlayer player{};
    g_activeFakePlayer = &player;
    FakeContainerManager mgr{};
    mgr.armor = &player.armor;
    mgr.inv = &player.inv;
    mgr.pocketUi = true;
    mgr.populateContainersMap({
        "armor_items",
        "combined_hotbar_and_inventory_items",
        "cursor_items",
    });
    FakeContainerScreenController screen(&mgr);

    setFakeStack(player.armor.slots[1], &netheriteChest, "netherite_chestplate");
    setFakeStack(player.inv.slots[20], &leatherChest, "leather_chestplate");
    setFakeStack(player.inv.slots[21], &ironChest, "iron_chestplate");
    setFakeStack(player.inv.slots[22], &diamondChest, "diamond_chestplate");

    AutoArmorModule mod;
    mod.enabled = true;
    mod.onMenuConfigChanged("equipDelayMs", "0");
    mod.onMenuConfigChanged("dropArmorOnGround", "true");
    mod.onMenuConfigChanged("dropDelayMs", "200");
    mod.onLocalPlayerTick(player.ptr());

    mod.onContainerTick(screen.ptr());
    assert(mgr.dropCalls == 1);
    assert(mgr.lastDroppedIndex == 20);

    g_nowMs += 50ULL;
    mod.onContainerTick(screen.ptr());
    assert(mgr.dropCalls == 1);
    g_nowMs += 149ULL;
    mod.onContainerTick(screen.ptr());
    assert(mgr.dropCalls == 1);

    // Exactly 200 ms after the previous attempt, the next piece may leave.
    g_nowMs += 1ULL;
    mod.onContainerTick(screen.ptr());
    assert(mgr.dropCalls == 2);
    assert(mgr.lastDroppedIndex == 21);

    // Zero restores the fastest one-drop-per-tick behaviour immediately.
    assert(mod.onMenuConfigChanged("dropDelayMs", "0"));
    g_nowMs += 1ULL;
    mod.onContainerTick(screen.ptr());
    assert(mgr.dropCalls == 3);
    assert(mgr.lastDroppedIndex == 22);

    g_activeFakePlayer = nullptr;
    std::cout << "[PASS] Ground drop delay controls pacing independently\n";
}

// A failed or temporarily blocked upgrade still has priority. The drop must not
// use the cooldown as permission to discard armor while a better piece waits.
void testGroundDropWaitsForAPendingUpgrade() {
    registerFakeManagerVtable();

    FakeItemDef ironChest("iron_chestplate", 240);
    FakeItemDef leatherChest("leather_chestplate", 81);
    FakeItemDef netheriteChest("netherite_chestplate", 592);

    AutoArmorModule::resetRuntimeForTest();
    AutoArmorModule::setClockOverrideForTest(&fakeClockMs);
    AutoArmorModule::setArmorContainerOverrideForTest(&fakeArmorContainerOverride);
    g_nbtTrees.clear();
    g_stackRawNames.clear();
    bedrocktools::sdk::armorledger::clearSession();

    FakePlayer player{};
    g_activeFakePlayer = &player;
    FakeContainerManager mgr{};
    mgr.allowSwap = false;
    mgr.armor = &player.armor;
    mgr.inv = &player.inv;
    mgr.pocketUi = true;
    mgr.populateContainersMap({
        "armor_items",
        "combined_hotbar_and_inventory_items",
        "cursor_items",
    });
    FakeContainerScreenController screen(&mgr);

    setFakeStack(player.armor.slots[1], &ironChest, "iron_chestplate");
    setFakeStack(player.inv.slots[20], &netheriteChest, "netherite_chestplate");
    setFakeStack(player.inv.slots[21], &leatherChest, "leather_chestplate");

    AutoArmorModule mod;
    mod.enabled = true;
    mod.onMenuConfigChanged("equipDelayMs", "0");
    mod.onMenuConfigChanged("dropArmorOnGround", "true");
    mod.onLocalPlayerTick(player.ptr());

    mod.onContainerTick(screen.ptr());
    assert(mgr.swapCalls == 1);
    assert(mgr.dropCalls == 0);

    // The failed slot is backed off, but the independent pending-upgrade check
    // in the drop path must still keep both inventory pieces alive.
    for (int tick = 0; tick < 3; ++tick) {
        g_nowMs += 100ULL;
        mod.onContainerTick(screen.ptr());
    }
    assert(mod.disposeCount() == 0);
    assert(mgr.dropCalls == 0);
    assert(fakeGetRawNameId(player.inv.slots[20].bytes.data()) == "netherite_chestplate");
    assert(fakeGetRawNameId(player.inv.slots[21].bytes.data()) == "leather_chestplate");

    g_activeFakePlayer = nullptr;
    std::cout << "[PASS] Ground drop waits for a failed or blocked upgrade\n";
}

// A piece that would be worn is never dropped from the inventory screen. The
// equip runs first; only after it completes may the drop consider leftovers.
void testOwnInventoryDropSparesAPieceItWouldWear() {
    registerFakeManagerVtable();

    FakeItemDef netheriteChest("netherite_chestplate", 592);
    FakeItemDef ironChest("iron_chestplate", 240);

    AutoArmorModule::resetRuntimeForTest();
    AutoArmorModule::setClockOverrideForTest(&fakeClockMs);
    AutoArmorModule::setArmorContainerOverrideForTest(&fakeArmorContainerOverride);
    g_nbtTrees.clear();
    g_stackRawNames.clear();
    bedrocktools::sdk::armorledger::clearSession();

    FakePlayer player{};
    g_activeFakePlayer = &player;
    FakeContainerManager mgr{};
    mgr.armor = &player.armor;
    mgr.inv = &player.inv;
    mgr.pocketUi = true;
    mgr.populateContainersMap({
        "armor_items",
        "combined_hotbar_and_inventory_items",
        "cursor_items",
    });
    FakeContainerScreenController screen(&mgr);

    // The only chestplate in the chest slot is worn; the one in the inventory
    // has nowhere better to go, so dropping it would rob the player.
    setFakeStack(player.armor.slots[1], &netheriteChest, "netherite_chestplate");
    setFakeStack(player.inv.slots[20], &ironChest, "iron_chestplate");

    AutoArmorModule mod;
    mod.enabled = true;
    mod.onMenuConfigChanged("equipDelayMs", "0");
    mod.onMenuConfigChanged("dropArmorOnGround", "true");
    mod.onLocalPlayerTick(player.ptr());

    // An empty boot slot with a pair of boots in the inventory: the boots are
    // the best thing for that slot, so they must survive the drop branch and
    // reach the equip path instead.
    FakeItemDef leatherBoots("leather_boots", 65);
    setFakeStack(player.inv.slots[21], &leatherBoots, "leather_boots");

    g_nowMs += 100ULL;
    mod.onContainerTick(screen.ptr());

    // First the boots are equipped. The beaten chestplate must wait.
    assert(mod.equipCount() == 1);
    assert(mgr.placeOneCalls == 1);
    assert(mgr.dropCalls == 0);
    assert(fakeGetRawNameId(player.inv.slots[20].bytes.data()) == "iron_chestplate");
    assert(fakeGetRawNameId(player.armor.slots[3].bytes.data()) == "leather_boots");

    // With the upgrade complete, the beaten chestplate can leave.
    g_nowMs += 100ULL;
    mod.onContainerTick(screen.ptr());
    assert(mgr.dropCalls == 1);
    assert(mgr.lastDroppedIndex == 20);
    assert(fakeGetRawNameId(player.inv.slots[20].bytes.data()).empty());

    g_activeFakePlayer = nullptr;
    std::cout << "[PASS] A piece the module would wear is equipped before the drop\n";
}

// A drop that works on its own, and only when asked for.
//
// This used to assert that the drop required Clean Up Armor plus the Drop
// target. That is exactly the coupling the user rejected: they wanted a drop
// they could switch on by itself, and with Clean Up off nothing ever happened
// -- the drop looked broken. Each case below therefore varies only the two
// independent switches and the two Clean Up radios, and the expected outcome is
// stated in terms of them alone.
void testOwnInventoryScreenIsOptIn() {
    registerFakeManagerVtable();

    FakeItemDef netheriteChest("netherite_chestplate", 592);
    FakeItemDef ironChest("iron_chestplate", 240);

    // dropOn / cleanUp / scope -> the leftover iron chestplate either leaves the
    // inventory onto the ground or stays put. There is no "target" argument any
    // more: Clean Up has no drop option, so the drop can only be its own switch.
    auto run = [&](bool dropOn, bool cleanUp, const char* scope,
                   int expectedDrops, int expectedDisposals) {
        AutoArmorModule::resetRuntimeForTest();
        AutoArmorModule::setClockOverrideForTest(&fakeClockMs);
        AutoArmorModule::setArmorContainerOverrideForTest(&fakeArmorContainerOverride);
        g_nbtTrees.clear();
        g_stackRawNames.clear();
        bedrocktools::sdk::armorledger::clearSession();

        FakePlayer player{};
        g_activeFakePlayer = &player;
        FakeContainerManager mgr{};
        mgr.armor = &player.armor;
        mgr.inv = &player.inv;
        mgr.pocketUi = true;
        mgr.populateContainersMap({
            "armor_items",
            "combined_hotbar_and_inventory_items",
            "cursor_items",
        });
        FakeContainerScreenController screen(&mgr);

        setFakeStack(player.armor.slots[1], &netheriteChest, "netherite_chestplate");
        setFakeStack(player.inv.slots[20], &ironChest, "iron_chestplate");

        AutoArmorModule mod;
        mod.enabled = true;
        mod.onMenuConfigChanged("equipDelayMs", "0");
        mod.onMenuConfigChanged("dropArmorOnGround", dropOn ? "true" : "false");
        mod.onMenuConfigChanged("cleanUpArmor", cleanUp ? "true" : "false");
        if (scope) mod.onMenuConfigChanged("disposalScope", scope);
        mod.onLocalPlayerTick(player.ptr());

        for (int tick = 0; tick < 3; ++tick) {
            mod.onContainerTick(screen.ptr());
            g_nowMs += 100ULL;
        }
        assert(mod.disposeCount() == static_cast<std::uint64_t>(expectedDisposals));
        assert(mgr.dropCalls == expectedDrops);
        // Nothing on this screen may be handed to a container: there is no
        // container open. A regression here would be a piece silently vanishing.
        assert(mgr.placeOneCalls == 0);
        g_activeFakePlayer = nullptr;
    };

    // The feature on its own: Clean Up off, Clean Up's scope untouched.
    run(true, false, nullptr, 1, 1);
    // The same with Clean Up's widest scope selected. That radio is a container
    // concept and must not decide anything about the drop.
    run(true, false, "All Spare Armor", 1, 1);
    // The feature off: nothing is dropped, whatever Clean Up is set to.
    run(false, false, nullptr, 0, 0);
    run(false, false, "All Spare Armor", 0, 0);
    // Clean Up on its own never turns the drop on. On the player's own
    // inventory there is no container to hand a piece to, so nothing happens --
    // that is the user's "Clean Up and the drop are separate things" rule.
    run(false, true, "All Spare Armor", 0, 0);
    run(false, true, nullptr, 0, 0);
    // And both together still drop exactly one piece, not two.
    run(true, true, "All Spare Armor", 1, 1);

    // A fresh install ships with both features off, so upgrading or installing
    // can never start throwing armor away on its own.
    AutoArmorModule fresh;
    assert(fresh.snapshotConfig().dropArmorOnGround == false);
    assert(fresh.snapshotConfig().cleanUpArmor == false);
    // Clean Up has exactly one destination now: the open container. There is no
    // setting anywhere under Clean Up that can send a piece to the ground.
    nlohmann::json freshSaved;
    fresh.saveConfig(freshSaved);
    assert(!freshSaved.contains("disposalTarget"));

    std::cout << "[PASS] The ground drop is its own switch and needs nothing else on\n";
}

} // namespace

int main() {
    testLibcxxStringBoxAbi();
    testClassificationAndTierOrdering();
    testEnchantmentsAndPriorityPresets();
    testSafetyGuardsAndDurabilityRescue();
    testHotbarTwoTickEquipAndRestore();
    testOpenInventoryPocketAndClassicUi();
    testCleanUpArmorDecisionRules();
    testCleanUpArmorSelection();
    testConfigPersistenceAndMenuCallbacks();
    testScreenToggleButton();
    testRealDeviceRegressions();
    testCleanUpReachesAChestNotJustAHopper();
    testArrivedDuringVisitIsInScopeWithoutTheLedger();
    testCleanUpHandsToTheContainerAndNeverDrops();
    testGroundDropWorksWithoutRttiSymbols();
    testGroundDropRefusesATableWithoutADropSlot();
    testGroundDropAcceptsASubclassManager();
    testGroundDropFromOwnInventoryScreen();
    testGroundDropEquipsStrongestBeforeDroppingWeakerOrEqual();
    testGroundDropDelayControlsPacing();
    testGroundDropWaitsForAPendingUpgrade();
    testOwnInventoryDropEquipsArmorOverANonArmorPiece();
    testOwnInventoryDropSparesAPieceItWouldWear();
    testOwnInventoryScreenIsOptIn();
    std::cout << "ALL AUTO ARMOR TESTS PASSED\n";
    return 0;
}
