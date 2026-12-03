// Host tests for the restored ChestStealer module and its native adapter.
// Build and run via ./scripts/run_tests.sh.
//
// The production sources are included directly, as in autoarmor_test.cpp.
// The tests use fake signatures and fake UI controller/manager objects; they do
// not validate the 1.26.60.X ABI, Android key delivery, UI-thread affinity or
// server acknowledgement. They cover the local policy, bounded adapter calls,
// config migration and guarded manager close behavior that can be exercised on
// a host.

#include "core/ContainerScreenController.cpp"

// The test observes session state directly, matching the existing
// production-source test pattern. Every standard library header the production
// translation unit reaches has to be included before `private` is redefined,
// so the macro only ever rewrites project headers.
#if __has_include(<bits/stdc++.h>)
#include <bits/stdc++.h>
#else
#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>
#endif
#include <nlohmann/json.hpp>

#define private public
#include "modules/player/cheststealer.cpp"
#undef private

#include <bedrocktools/events/EventBus.hpp>

#include <array>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <map>
#include <string>
#include <unordered_map>
#include <vector>

namespace {

template <class T>
void writeAt(std::byte* base, std::size_t offset, const T& value) {
    std::memcpy(base + offset, &value, sizeof(value));
}

template <class T>
void writeAt(void* base, std::size_t offset, const T& value) {
    writeAt(static_cast<std::byte*>(base), offset, value);
}

// ---------------------------------------------------------------------------
// Fake items and item-stack layout used by the adapter.
// ---------------------------------------------------------------------------

struct FakeItem {
    void* vtablePtr = nullptr;
    void* vtable[64]{};
    short maxDamage = 0;
};

short fakeMaxDamage(const void* self) {
    return static_cast<const FakeItem*>(self)->maxDamage;
}

FakeItem makeItem(short maxDamage = 0) {
    FakeItem item;
    item.maxDamage = maxDamage;
    item.vtable[off::VTable::ItemGetMaxDamage] = reinterpret_cast<void*>(&fakeMaxDamage);
    item.vtablePtr = item.vtable;
    return item;
}

struct FakeStack {
    alignas(8) std::array<std::byte, off::Inventory::ItemStackSize> bytes{};
    FakeItem* item = nullptr;
    void* counter = nullptr; // points at `counterStorage`, which points at item
    void* counterStorage = nullptr;

    FakeStack() = default;

    void set(FakeItem& itemDef, const std::string& name, int count = 1, bool valid = true) {
        bytes.fill(std::byte{0});
        item = &itemDef;
        counterStorage = item;
        counter = &counterStorage;
        writeAt(bytes.data(), off::Inventory::ItemStackItemCounter, counter);
        writeAt(bytes.data(), off::Inventory::ItemStackCount, static_cast<std::uint8_t>(count));
        writeAt(bytes.data(), off::Inventory::ItemStackValid, static_cast<std::uint8_t>(valid ? 1 : 0));
        rawNames[bytes.data()] = name;
    }

    void markBlock() {
        writeAt(bytes.data(), 0x18, static_cast<const void*>(&counterStorage));
    }

    void clear() {
        bytes.fill(std::byte{0});
        item = nullptr;
        counter = nullptr;
        counterStorage = nullptr;
        rawNames.erase(bytes.data());
    }

    static std::unordered_map<const void*, std::string> rawNames;
};

std::unordered_map<const void*, std::string> FakeStack::rawNames;

std::string fakeRawNameId(const void* stack) {
    const auto it = FakeStack::rawNames.find(stack);
    return it == FakeStack::rawNames.end() ? std::string{} : it->second;
}

short fakeDamage(const void*) { return 0; }

// The adapter's native get-stack entry point is identified with signatures. The
// fake returns the table entry so a test can observe exactly which slots it
// touches. The auto-place fake performs a configurable local move.
struct FakeScreen {
    std::array<FakeStack, 60> slots{};
    std::vector<int> stackCalls;
    std::vector<int> autoPlaceCalls;
    bool autoPlaceSucceeds = true;
    int removedPerMove = 1;
    // A screen that does not bind the container grid at all (a crafting table,
    // an anvil, a trade screen). The game answers such a request with its one
    // shared "no such collection" object, which this models with a single
    // stack every unbound lookup returns.
    bool bindsContainer = true;
    FakeStack missingCollectionStack{};

    static FakeScreen* current;
    static const void* getItemStack(void*, const std::string& collection, int slot) {
        if (!current) return nullptr;
        if (collection != "container_items" || !current->bindsContainer) {
            // Every collection the screen does not bind yields the same object.
            return current->missingCollectionStack.bytes.data();
        }
        if (slot < 0 || slot >= static_cast<int>(current->slots.size())) return nullptr;
        current->stackCalls.push_back(slot);
        return current->slots[static_cast<std::size_t>(slot)].bytes.data();
    }
    static void handleAutoPlace(void*, int amount, const std::string& collection, int slot) {
        if (!current || collection != "container_items") return;
        if (slot < 0 || slot >= static_cast<int>(current->slots.size())) return;
        current->autoPlaceCalls.push_back(slot);
        if (!current->autoPlaceSucceeds) return;
        FakeStack& stack = current->slots[static_cast<std::size_t>(slot)];
        const int count = stack.bytes[off::Inventory::ItemStackCount] == std::byte{0}
                              ? 0
                              : std::to_integer<int>(stack.bytes[off::Inventory::ItemStackCount]);
        if (count <= 0) return;
        const int next = count > current->removedPerMove ? count - current->removedPerMove : 0;
        stack.bytes[off::Inventory::ItemStackCount] = static_cast<std::byte>(next);
        if (next == 0) {
            // Keep the item name map stable for the "before"/"after" checks.
            stack.bytes[off::Inventory::ItemStackValid] = std::byte{0};
        }
        (void)amount;
    }
};

FakeScreen* FakeScreen::current = nullptr;

// ---------------------------------------------------------------------------
// Fake manager/controller layouts used by bounds and close.
// ---------------------------------------------------------------------------

struct alignas(8) FakeString {
    std::array<std::uint8_t, 24> raw{};
    explicit FakeString(std::string_view text) {
        if (text.size() <= 22) {
            raw[0] = static_cast<std::uint8_t>(text.size() << 1);
            std::memcpy(raw.data() + 1, text.data(), text.size());
        } else {
            const std::uint64_t cap = (text.size() + 1) | 1ULL;
            const std::uint64_t size = text.size();
            const std::uint64_t pointer = reinterpret_cast<std::uintptr_t>(text.data());
            std::memcpy(raw.data(), &cap, sizeof(cap));
            std::memcpy(raw.data() + 8, &size, sizeof(size));
            std::memcpy(raw.data() + 16, &pointer, sizeof(pointer));
        }
    }
};
static_assert(sizeof(FakeString) == 24);

struct FakeContainerModel {
    void* vtablePtr = nullptr;
    void* vtable[8]{};
    int size = 0;
    static int getContainerSize(const void* self) {
        return static_cast<const FakeContainerModel*>(self)->size;
    }
    explicit FakeContainerModel(int slots = 0) : size(slots) {
        vtable[5] = reinterpret_cast<void*>(&getContainerSize);
        vtablePtr = vtable;
    }
};

struct FakeContainerController {
    void* model = nullptr;
    explicit FakeContainerController(FakeContainerModel* value = nullptr) : model(value) {}
};

struct alignas(8) FakeMapNode {
    void* next = nullptr;
    std::size_t hash = 0;
    FakeString key;
    void* controller = nullptr;
    explicit FakeMapNode(std::string_view name, void* ctrl) : key(name), controller(ctrl) {}
};
static_assert(offsetof(FakeMapNode, next) == off::Inventory::ContainerMapNodeNext);
static_assert(offsetof(FakeMapNode, key) == off::Inventory::ContainerMapNodeKey);
static_assert(offsetof(FakeMapNode, controller) == off::Inventory::ContainerMapNodeControllerPtr);

struct FakeManager {
    alignas(8) std::array<std::byte, 0x100> bytes{};
    void* vtable[32]{};
    int closeCalls = 0;
    int fakeCloseCalls = 0;
    std::vector<FakeMapNode> nodes;
    std::vector<std::string> names;

    static void closeContainers(void* self) {
        ++static_cast<FakeManager*>(self)->fakeCloseCalls;
    }

    FakeManager() {
        vtable[off::VTable::ContainerManagerControllerCloseContainers] =
            reinterpret_cast<void*>(&closeContainers);
        writeAt(bytes.data(), 0, static_cast<void*>(vtable));
        writeAt(bytes.data(), off::Inventory::ContainerManagerControllerSimulation,
                static_cast<void*>(nullptr));
    }

    void setCollections(std::initializer_list<std::pair<std::string, void*>> collections) {
        nodes.clear();
        names.clear();
        names.reserve(collections.size());
        nodes.reserve(collections.size());
        for (const auto& [name, controller] : collections) {
            names.emplace_back(name);
            nodes.emplace_back(names.back(), controller);
        }
        for (std::size_t i = 0; i + 1 < nodes.size(); ++i) nodes[i].next = &nodes[i + 1];
        void* first = nodes.empty() ? nullptr : static_cast<void*>(&nodes[0]);
        writeAt(bytes.data(), off::Inventory::ContainerManagerControllerContainersFirstNode, first);
        writeAt(bytes.data(), off::Inventory::ContainerManagerControllerContainersSize,
                nodes.size());
    }

    void* ptr() { return bytes.data(); }
};

struct FakeScreenController {
    alignas(8) std::array<std::byte, 0xF00> bytes{};
    explicit FakeScreenController(FakeManager* manager = nullptr) {
        writeAt(bytes.data(), off::Inventory::ContainerScreenControllerManager,
                manager ? manager->ptr() : nullptr);
    }
    void* ptr() { return bytes.data(); }
};

// ---------------------------------------------------------------------------
// Fake block/player/client path used by local chest identification.
// ---------------------------------------------------------------------------

struct FakeBlock {
    alignas(8) std::array<std::byte, 0x100> bytes{};

    explicit FakeBlock(std::string blockName = {}) : name(blockName) {
        writeAt(bytes.data(), off::Block::mBlockType, static_cast<void*>(typeBytes.data()));
        // HashedString::mString is a libc++ std::string owned by the game, so
        // the fixture lays one out byte for byte (the same encoding the
        // manager's map keys use) instead of a host std::string object: the
        // production decoder reads the game's libc++ layout, not this
        // compiler's.
        constexpr std::size_t nameOffset = off::BlockType::mNameInfo +
                                           off::NameInfo::mFullName +
                                           off::HashedString::mString;
        new (typeBytes.data() + nameOffset) FakeString(name);
    }
    // Long names are stored out of line, so the characters must outlive the
    // constructor; FakeString points at this member.
    std::string name;
    alignas(8) std::array<std::byte, 0x100> typeBytes{};
    void* ptr() { return bytes.data(); }
};

struct FakeDimension {
    alignas(8) std::array<std::byte, 0x400> bytes{};
    explicit FakeDimension(void* blockSource = nullptr) {
        writeAt(bytes.data(), off::Dimension::mBlockSource, blockSource);
    }
    void* ptr() { return bytes.data(); }
};

struct FakePlayer {
    alignas(8) std::array<std::byte, 0x400> bytes{};
    // Actor::mEntityContext is an inline EntityContext: two registry
    // references then the entity id. The worn-armor walk checks those two
    // words before handing anything to the component lookup, so a fake that
    // left them zero would model a build whose layout does not hold.
    alignas(8) std::array<std::byte, 0x80> entityRegistry{};
    alignas(8) std::array<std::byte, 0x80> enttRegistry{};
    explicit FakePlayer(FakeDimension* dim = nullptr, bool withEntityContext = true) {
        writeAt(bytes.data(), off::Actor::mDimension,
                dim ? dim->ptr() : nullptr);
        if (withEntityContext) {
            writeAt(bytes.data(), off::Actor::mEntityContext, entityRegistry.data());
            writeAt(bytes.data(), off::Actor::mEntityContext + sizeof(void*), enttRegistry.data());
        }
    }
    void* ptr() { return bytes.data(); }
};

struct FakeClient {
    void* vtablePtr = nullptr;
    void* vtable[64]{};
    FakePlayer* player = nullptr;
    static void* getLocalPlayer(void* self) {
        auto* client = static_cast<FakeClient*>(self);
        return client->player ? client->player->ptr() : nullptr;
    }
    explicit FakeClient(FakePlayer* local = nullptr) : player(local) {
        vtable[off::VTable::ClientInstanceGetLocalPlayer] =
            reinterpret_cast<void*>(&getLocalPlayer);
        vtablePtr = vtable;
    }
    void* ptr() { return this; }
};

std::map<std::string, FakeBlock> g_blocks;
FakeClient* g_client = nullptr;
int g_closeGameScreenCalls = 0;
int g_injectKeyCalls = 0;
bool g_closeGameScreenResult = false;

const void* fakeGetBlock(void*, const bedrocktools::sdk::BlockPos* position, int) {
    if (!position) return nullptr;
    const auto it = g_blocks.find(std::to_string(position->x) + "," +
                                  std::to_string(position->y) + "," +
                                  std::to_string(position->z));
    return it == g_blocks.end() ? nullptr : it->second.ptr();
}

void setBlock(const bedrocktools::sdk::BlockPos& position, const std::string& name) {
    const std::string key = std::to_string(position.x) + "," + std::to_string(position.y) +
                            "," + std::to_string(position.z);
    g_blocks.erase(key);
    g_blocks.emplace(std::piecewise_construct, std::forward_as_tuple(key),
                     std::forward_as_tuple(name));
}

void clearWorld() {
    g_blocks.clear();
    g_client = nullptr;
    FakeScreen::current = nullptr;
    g_closeGameScreenCalls = 0;
    g_injectKeyCalls = 0;
    g_closeGameScreenResult = false;
}

// Signature hooks are the only native entry points the adapter calls.
std::unordered_map<bedrocktools::memory::SignatureId, std::uintptr_t> g_signatures;

void* bareControllerForTest() {
    static std::array<std::byte, 0xF00> bare{};
    bare.fill(std::byte{0});
    return bare.data();
}

// The version string the fake game reports. The production code only uses an
// offset-derived layout on a build those offsets were read from, so the tests
// drive that gate explicitly.
std::string g_gameVersion = "1.26.60.4";

// How often the production code walked the game's equipment component.
int g_equipmentReads = 0;

// What the fake game reports the player is wearing, and whether that armor
// container could be read at all. The two are different answers: an unread
// container must not be mistaken for an empty one.
bool g_wornArmorReadable = true;
void* g_wornArmor[4] = {};

void resetGame() {
    // Modules subscribe to the shared bus in onInit() and the registry owns
    // them for the whole process, so nothing unsubscribes. Each test builds
    // its module on the stack, so the bus is emptied first: otherwise a
    // publish would reach the previous test's destroyed module.
    bedrocktools::events::bus().clear();
    g_gameVersion = "1.26.60.4";
    g_equipmentReads = 0;
    g_wornArmorReadable = true;
    for (void*& worn : g_wornArmor) worn = nullptr;
    pl::memory::clearFakeVtableFunctions();
    // ContainerModel::getContainerSize is only called when the model's slot 5
    // really is that class's implementation; the fake RTTI table says so.
    pl::memory::setFakeVtableFunction(
        "14ContainerModel", 5, reinterpret_cast<std::uintptr_t>(&FakeContainerModel::getContainerSize));
    g_signatures.clear();
    g_signatures[bedrocktools::memory::SignatureId::BlockSourceGetBlock] =
        reinterpret_cast<std::uintptr_t>(&fakeGetBlock);
    g_signatures[bedrocktools::memory::SignatureId::ItemStackBaseGetRawNameId] =
        reinterpret_cast<std::uintptr_t>(&fakeRawNameId);
    g_signatures[bedrocktools::memory::SignatureId::ItemStackBaseGetDamageValue] =
        reinterpret_cast<std::uintptr_t>(&fakeDamage);
    g_signatures[bedrocktools::memory::SignatureId::ContainerScreenControllerGetItemStack] =
        reinterpret_cast<std::uintptr_t>(&FakeScreen::getItemStack);
    g_signatures[bedrocktools::memory::SignatureId::ContainerScreenControllerHandleAutoPlace] =
        reinterpret_cast<std::uintptr_t>(&FakeScreen::handleAutoPlace);
}

} // namespace

// ---------------------------------------------------------------------------
// Host definitions for production externals.
// ---------------------------------------------------------------------------
namespace bedrocktools::memory {
std::uintptr_t resolve(SignatureId id) {
    const auto it = g_signatures.find(id);
    return it == g_signatures.end() ? 0 : it->second;
}
} // namespace bedrocktools::memory

namespace bedrocktools::core::gamehooks {
void* clientInstance() { return g_client ? g_client->ptr() : nullptr; }
std::string gameVersion() { return g_gameVersion; }
}

namespace bedrocktools::huditems {
EquipmentStacks getEquipmentStacks(void* player) {
    ++g_equipmentReads;
    EquipmentStacks result;
    if (!g_client || !g_client->player || player != g_client->player->ptr()) return result;
    // Whether the game exposes a readable armor container at all, and what it
    // holds. A test that leaves g_wornArmorReadable false models a build whose
    // component layout could not be validated.
    result.armorContainerRead = g_wornArmorReadable;
    if (!result.armorContainerRead) return result;
    for (int i = 0; i < 4; ++i) result.armor[i] = g_wornArmor[i];
    return result;
}
}

namespace bedrocktools::launcher {
bool closeGameScreen() {
    ++g_closeGameScreenCalls;
    return g_closeGameScreenResult;
}
bool injectGameKey(GameKey) {
    ++g_injectKeyCalls;
    return g_closeGameScreenResult;
}
}

namespace {

using bedrocktools::sdk::ContainerBounds;
using bedrocktools::sdk::ContainerScreenController;
using bedrocktools::sdk::ItemStack;

void testAdapterStackAbiAndBounds() {
    resetGame();
    FakeItem dirt = makeItem();
    FakeScreen screen;
    FakeScreen::current = &screen;
    screen.slots[0].set(dirt, "minecraft:dirt", 12);
    screen.slots[53].set(dirt, "minecraft:stone", 1);

    const ContainerScreenController controller(reinterpret_cast<void*>(0x1234));
    const ItemStack first = controller.stack("container_items", 0);
    assert(first.valid());
    assert(!first.empty());
    assert(first.count() == 12);
    assert(first.rawNameId() == "minecraft:dirt");
    assert(first.isBlock() == false); // fake block pointer is null
    assert(controller.stack("container_items", -1).empty());
    assert(controller.stack("container_items", 54).empty());
    assert((screen.stackCalls == std::vector<int>{0}));

    // No manager at 0xE80: hard cap only, not a claimed container size.
    std::array<std::byte, 0xF00> bare{};
    ContainerScreenController bareController(bare.data());
    ContainerBounds bounds = bareController.bounds("container_items");
    assert(bounds.slots == 54);
    assert(!bounds.exact);

    // Map understood but no such collection: do not touch it.
    FakeManager manager;
    FakeScreenController screenController(&manager);
    ContainerScreenController nativeController(screenController.ptr());
    manager.setCollections({{"inventory_items", &screen.slots[0]}});
    bounds = nativeController.bounds("container_items");
    assert(bounds.slots == 0 && bounds.exact);

    // Recognized collection with a valid model yields an exact size.
    FakeContainerModel model(27);
    FakeContainerController containerController(&model);
    manager.setCollections({{"container_items", &containerController}});
    bounds = nativeController.bounds("container_items");
    assert(bounds.slots == 27 && bounds.exact);

    // Invalid model size is rejected rather than trusted.
    model.size = 55;
    bounds = nativeController.bounds("container_items");
    assert(bounds.slots == 54 && !bounds.exact);
    model.size = 0;
    bounds = nativeController.bounds("container_items");
    assert(bounds.slots == 54 && !bounds.exact);

    // A manager map that cannot be walked must not be dereferenced.
    manager.setCollections({});
    writeAt(manager.bytes.data(), off::Inventory::ContainerManagerControllerContainersSize,
            std::size_t{99});
    writeAt(manager.bytes.data(), off::Inventory::ContainerManagerControllerContainersFirstNode,
            reinterpret_cast<void*>(0x10));
    bounds = nativeController.bounds("container_items");
    assert(bounds.slots == 54 && !bounds.exact);

    std::cout << "[PASS] adapter stack ABI and bounded container discovery\n";
}

void testAdapterAutoPlaceAndCloseGuards() {
    resetGame();
    FakeItem dirt = makeItem();
    FakeScreen screen;
    FakeScreen::current = &screen;
    screen.slots[3].set(dirt, "minecraft:dirt", 8);

    FakeManager manager;
    FakeContainerModel model(27);
    FakeContainerController containerController(&model);
    manager.setCollections({{"container_items", &containerController}});
    FakeScreenController screenController(&manager);
    ContainerScreenController controller(screenController.ptr());

    assert(controller.autoPlace("container_items", 3));
    assert((screen.autoPlaceCalls == std::vector<int>{3}));
    assert(screen.slots[3].bytes[off::Inventory::ItemStackCount] == std::byte{7});
    assert(!controller.autoPlace("container_items", 54));
    assert(!controller.autoPlace("inventory_items", 3));

    // The fake vtable close is shared with the fake base vtable, as the guard
    // requires. A differing implementation must be refused.
    assert(controller.close());
    assert(manager.fakeCloseCalls == 1);
    pl::memory::setFakeVtableFunction(
        "26ContainerManagerController", off::VTable::ContainerManagerControllerCloseContainers,
        reinterpret_cast<std::uintptr_t>(&FakeManager::closeContainers));
    assert(controller.close());
    assert(manager.fakeCloseCalls == 2);
    manager.vtable[off::VTable::ContainerManagerControllerCloseContainers] =
        reinterpret_cast<void*>(reinterpret_cast<std::uintptr_t>(&FakeManager::closeContainers) + 4);
    assert(!controller.close());
    assert(manager.fakeCloseCalls == 2);
    pl::memory::setFakeVtableFunction("26ContainerManagerController",
                                      off::VTable::ContainerManagerControllerCloseContainers, 0);

    // No manager at all: close is unavailable, no launcher call is implied.
    std::array<std::byte, 0xF00> bare{};
    ContainerScreenController bareController(bare.data());
    assert(!bareController.close());

    std::cout << "[PASS] adapter auto-place and guarded manager close\n";
}

void testArmorPolicyAndClassification() {
    namespace cs = cheststealer;
    assert(cs::armorSlotOf("diamond_helmet") == cs::ArmorSlot::Helmet);
    assert(cs::armorSlotOf("elytra") == cs::ArmorSlot::None);
    assert(cs::armorMaterialRank("leather_boots") < cs::armorMaterialRank("iron_boots"));
    assert(cs::armorMaterialRank("iron_boots") < cs::armorMaterialRank("netherite_boots"));
    assert(cs::armorMaterialRank("myaddon_boots") > cs::armorMaterialRank("netherite_boots"));

    cs::ArmorSet worn;
    worn.remember(cs::ArmorSlot::Helmet, cs::ArmorScore{5, 165, 100});
    assert(worn.wouldImprove(cs::ArmorSlot::Helmet, cs::ArmorScore{7, 300, 300}));
    assert(!worn.wouldImprove(cs::ArmorSlot::Helmet, cs::ArmorScore{5, 165, 50}));
    assert(worn.wouldImprove(cs::ArmorSlot::Boots, cs::ArmorScore{0, 0, 0}));

    cs::ArmorTargets targets;
    targets.strongest.remember(cs::ArmorSlot::Helmet, cs::ArmorScore{7, 300, 300});
    targets.taken.remember(cs::ArmorSlot::Helmet, cs::ArmorScore{7, 300, 300});
    assert(!armorIsWanted(cs::ArmorPolicy{true, false}, targets, worn, true,
                          cs::ArmorSlot::Helmet, cs::ArmorScore{5, 165, 165}));
    assert(!armorIsWanted(cs::ArmorPolicy{true, false}, targets, worn, true,
                          cs::ArmorSlot::Helmet, cs::ArmorScore{7, 300, 300}));

    // Upgrade-only with no answer about the worn armor leaves the piece, while
    // the same unread state without the option is not allowed to block a take.
    cs::ArmorTargets fresh;
    assert(!armorIsWanted(cs::ArmorPolicy{false, true}, fresh, worn, false,
                          cs::ArmorSlot::Boots, cs::ArmorScore{7, 300, 300}));
    assert(armorIsWanted(cs::ArmorPolicy{false, false}, fresh, worn, false,
                         cs::ArmorSlot::Boots, cs::ArmorScore{7, 300, 300}));
    // An item that is not one of the four worn slots is never gated by it.
    assert(armorIsWanted(cs::ArmorPolicy{true, true}, fresh, worn, false,
                         cs::ArmorSlot::None, cs::ArmorScore{}));

    std::cout << "[PASS] armor policy and classification\n";
}

void testCategoryFiltersAndStorageRules() {
    FakeItem dirt = makeItem();
    FakeItem sword = makeItem(100);
    FakeItem helmet = makeItem(165);
    FakeStack dirtStack;
    FakeStack swordStack;
    FakeStack helmetStack;
    FakeStack unknownStack;
    dirtStack.set(dirt, "minecraft:dirt", 64);
    dirtStack.markBlock();
    swordStack.set(sword, "minecraft:iron_sword", 1);
    helmetStack.set(helmet, "minecraft:iron_helmet", 1);
    unknownStack.set(dirt, "", 1);

    ItemFilters all;
    ArmorPolicy noArmorRules;
    ItemClassification classification;
    assert(shouldTake(all, ItemStack(dirtStack.bytes.data()), noArmorRules, classification));
    ItemFilters noBlocks;
    noBlocks.blocks = false;
    classification = {};
    assert(!shouldTake(noBlocks, ItemStack(dirtStack.bytes.data()), noArmorRules, classification));
    assert(shouldTake(noBlocks, ItemStack(swordStack.bytes.data()), noArmorRules, classification));
    assert(shouldTake(noBlocks, ItemStack(helmetStack.bytes.data()), noArmorRules, classification));
    ItemFilters onlyBlocks;
    onlyBlocks.armor = false;
    onlyBlocks.tools = false;
    onlyBlocks.other = false;
    classification = {};
    assert(!shouldTake(onlyBlocks, ItemStack(swordStack.bytes.data()), noArmorRules, classification));
    classification = {};
    assert(shouldTake(onlyBlocks, ItemStack(dirtStack.bytes.data()), noArmorRules, classification));

    // An unknown name with a selective filter never moves; with all categories
    // selected the original behavior is preserved.
    classification = {};
    assert(shouldTake(all, ItemStack(unknownStack.bytes.data()), noArmorRules, classification));
    classification = {};
    assert(!shouldTake(noBlocks, ItemStack(unknownStack.bytes.data()), noArmorRules, classification));

    assert(classifyStorageBlock("minecraft:chest").slots == 27);
    assert(classifyStorageBlock("minecraft:trapped_chest").merges);
    assert(classifyStorageBlock("minecraft:ender_chest").slots == 27);
    assert(classifyStorageBlock("minecraft:barrel").slots == 27);
    assert(classifyStorageBlock("minecraft:red_shulker_box").slots == 27);
    assert(classifyStorageBlock("minecraft:hopper").slots == 5);
    assert(classifyStorageBlock("minecraft:dispenser").slots == 9);
    assert(classifyStorageBlock("minecraft:dropper").slots == 9);
    assert(classifyStorageBlock("minecraft:exposed_copper_chest").slots == 27);
    assert(!classifyStorageBlock("minecraft:crafting_table").storage);

    std::cout << "[PASS] category filters and storage classification\n";
}

void testConfigMigrationAndPersistence() {
    ChestStealerModule module;
    nlohmann::json json;
    json["autoClose"] = false;
    json["delay"] = 5000;
    json["stealMode"] = std::string("2,Anything");
    json["takeBlocks"] = true; // explicit toggles take precedence over stealMode
    module.loadConfig(json);

    nlohmann::json saved;
    module.saveConfig(saved);
    assert(saved["autoClose"].get<bool>() == false);
    assert(saved["delay"].get<int>() == 1000);
    assert(saved["takeBlocks"].get<bool>() == true);
    assert(saved.contains("takeArmor") && saved.contains("takeTools") && saved.contains("takeOther"));
    assert(saved["bestArmorOnly"].get<bool>() == true);
    assert(saved["armorUpgradeOnly"].get<bool>() == false);
    assert(!saved.contains("stealMode"));

    // Old radio-only config maps to the independent toggles.
    ChestStealerModule migrated;
    nlohmann::json old;
    old["stealMode"] = std::string("3,Tools only");
    migrated.loadConfig(old);
    nlohmann::json migratedSaved;
    migrated.saveConfig(migratedSaved);
    assert(!migratedSaved["takeBlocks"].get<bool>());
    assert(!migratedSaved["takeArmor"].get<bool>());
    assert(migratedSaved["takeTools"].get<bool>());
    assert(!migratedSaved["takeOther"].get<bool>());

    std::cout << "[PASS] config keys, clamping, and stealMode migration\n";
}

void testLocalIdentificationAndBoundedSession() {
    resetGame();
    clearWorld();

    FakeItem dirt = makeItem();
    FakeScreen screen;
    FakeScreen::current = &screen;
    screen.slots[0].set(dirt, "minecraft:dirt", 3);

    FakeManager manager;
    FakeContainerModel model(27);
    FakeContainerController containerController(&model);
    manager.setCollections({{"container_items", &containerController}});
    FakeScreenController controller(&manager);

    FakeDimension dimension(reinterpret_cast<void*>(0x1));
    FakePlayer player(&dimension);
    FakeClient client(&player);
    g_client = &client;
    const bedrocktools::sdk::BlockPos chestPosition{10, 64, 10};
    setBlock(chestPosition, "minecraft:chest");
    setBlock({11, 64, 10}, "minecraft:chest");

    ChestStealerModule module;
    module.onInit();
    module.setMasterEnabled(true);
    assert(module.enabled);

    // Arm via a local UseItemOn, then open the screen. The local double-chest
    // bound must win over the fake model's 27 without probing outside it.
    bedrocktools::events::GameModeActionEvent action(
        bedrocktools::events::GameModeType::SurvivalMode,
        bedrocktools::events::GameModeAction::UseItemOn,
        nullptr,
        false,
        false,
        &chestPosition);
    bedrocktools::events::bus().publish(action);
    bedrocktools::events::ScreenStateEvent opened{
        bedrocktools::events::ScreenKind::Container,
        bedrocktools::events::ScreenPhase::Opened,
        controller.ptr()};
    bedrocktools::events::bus().publish(opened);

    assert(module.m_active);
    // The local double-chest bound and the native model bound intersect.
    assert(module.m_slots == 27);
    assert(module.m_boundsExact);
    assert(module.m_sessionIdentified);
    assert(module.m_rememberedChestPosition.x == 10);

    // A server/virtual screen with a readable native manager may have an exact
    // bound, but it never gains local block identity or armor memory.
    ChestStealerModule serverModule;
    serverModule.onInit();
    serverModule.setMasterEnabled(true);
    bedrocktools::events::ScreenStateEvent serverOpened{
        bedrocktools::events::ScreenKind::Container,
        bedrocktools::events::ScreenPhase::Opened,
        controller.ptr()};
    bedrocktools::events::bus().publish(serverOpened);
    assert(serverModule.m_active);
    assert(serverModule.m_slots == 27);
    assert(serverModule.m_boundsExact);
    assert(!serverModule.m_sessionIdentified);

    // With no manager the only bound is the defensive cap, explicitly marked
    // unknown. It is not an inferred container size.
    ChestStealerModule unknownModule;
    unknownModule.onInit();
    unknownModule.setMasterEnabled(true);
    bedrocktools::events::ScreenStateEvent unknownOpened{
        bedrocktools::events::ScreenKind::Container,
        bedrocktools::events::ScreenPhase::Opened,
        bareControllerForTest()};
    bedrocktools::events::bus().publish(unknownOpened);
    assert(unknownModule.m_active);
    assert(unknownModule.m_slots == 54);
    assert(!unknownModule.m_boundsExact);
    assert(!unknownModule.m_sessionIdentified);

    // Close events for a different controller do not end this session.
    bedrocktools::events::ScreenStateEvent otherClosed{
        bedrocktools::events::ScreenKind::Container,
        bedrocktools::events::ScreenPhase::Closed,
        reinterpret_cast<void*>(0xdeadbeef)};
    bedrocktools::events::bus().publish(otherClosed);
    assert(module.m_active);
    bedrocktools::events::ScreenStateEvent closed{
        bedrocktools::events::ScreenKind::Container,
        bedrocktools::events::ScreenPhase::Closed,
        controller.ptr()};
    bedrocktools::events::bus().publish(closed);
    assert(!module.m_active);

    module.setMasterEnabled(false);
    serverModule.setMasterEnabled(false);
    unknownModule.setMasterEnabled(false);
    clearWorld();
    std::cout << "[PASS] local identification, bounded sessions, and close events\n";
}

void testAutoCloseUsesManagerThenGatedKeyFallback() {
    resetGame();
    clearWorld();

    FakeScreen screen;
    FakeScreen::current = &screen;
    FakeManager manager;
    FakeContainerModel model(5);
    FakeContainerController containerController(&model);
    manager.setCollections({{"container_items", &containerController}});
    FakeScreenController controller(&manager);

    ChestStealerModule module;
    module.onInit();
    module.setMasterEnabled(true);
    module.m_active = true;
    module.m_controller = controller.ptr();
    module.m_slots = 5;
    module.requestClose();
    assert(module.m_closing);
    assert(manager.fakeCloseCalls == 1);
    assert(module.m_closeFallbackSent); // native close must not inject Escape later
    assert(g_closeGameScreenCalls == 0);

    // Manager close unavailable: fall back to the gated launcher bridge.
    void* noManagerController = bareControllerForTest();
    ChestStealerModule fallback;
    fallback.onInit();
    fallback.setMasterEnabled(true);
    fallback.m_active = true;
    fallback.m_controller = noManagerController;
    fallback.m_slots = 5;
    fallback.requestClose();
    assert(g_closeGameScreenCalls == 1);
    assert(!g_closeGameScreenResult);
    // The fallback failed; the module must not keep injecting keys.
    assert(!fallback.m_active);
    assert(!fallback.m_closing);

    // A successful launcher fallback remains in the closing state; the game's
    // own close event ends it.
    ChestStealerModule accepted;
    accepted.onInit();
    accepted.setMasterEnabled(true);
    accepted.m_active = true;
    accepted.m_controller = noManagerController;
    accepted.m_slots = 5;
    g_closeGameScreenResult = true;
    accepted.requestClose();
    assert(accepted.m_closing);
    assert(g_closeGameScreenCalls == 2);

    std::cout << "[PASS] Auto Close manager primary and gated key fallback\n";
}

void testBoundedStealMovesAndRefusal() {
    resetGame();
    clearWorld();

    FakeItem dirt = makeItem();
    FakeScreen screen;
    FakeScreen::current = &screen;
    screen.slots[0].set(dirt, "minecraft:dirt", 2);
    screen.slots[1].set(dirt, "minecraft:dirt", 1);

    FakeManager manager;
    FakeContainerModel model(2);
    FakeContainerController containerController(&model);
    manager.setCollections({{"container_items", &containerController}});
    FakeScreenController controller(&manager);

    ChestStealerModule module;
    module.onInit();
    module.setMasterEnabled(true);
    module.m_autoClose = false;
    module.m_active = true;
    module.m_controller = controller.ptr();
    module.m_slots = 2;
    module.m_boundsExact = true;

    // Refused moves are skipped instead of retried forever; once every matching
    // slot has refused, the session ends (Auto Close off).
    screen.autoPlaceSucceeds = false;
    module.m_nextStepAt = {};
    module.step();
    assert((screen.stackCalls == std::vector<int>{0, 1}));
    assert((screen.autoPlaceCalls == std::vector<int>{0}));
    assert(module.m_pending);
    assert(module.m_pendingSlot == 0);

    module.m_nextStepAt = {};
    module.step();
    assert((screen.autoPlaceCalls == std::vector<int>{0, 1}));
    assert(module.m_pending);
    assert(module.m_pendingSlot == 1);
    assert(module.m_refusedSlots == 1);

    module.m_nextStepAt = {};
    module.step();
    assert((screen.autoPlaceCalls == std::vector<int>{0, 1}));
    assert(!module.m_active);

    std::cout << "[PASS] bounded steal moves and refusal handling\n";
}

// ---------------------------------------------------------------------------
// A game build the container offsets were NOT derived from (the 1.26.66 crash
// report). Opening a chest must not call anything the layout cannot back.
// ---------------------------------------------------------------------------

void testUnverifiedBuildTakesNoOffsetDerivedPath() {
    resetGame();
    clearWorld();
    g_gameVersion = "1.26.66.2";
    assert(!bedrocktools::sdk::containerAbiTrusted());

    FakeItem dirt = makeItem();
    FakeScreen screen;
    FakeScreen::current = &screen;
    screen.slots[0].set(dirt, "minecraft:dirt", 3);

    FakeManager manager;
    FakeContainerModel model(27);
    FakeContainerController containerController(&model);
    manager.setCollections({{"container_items", &containerController}});
    FakeScreenController controller(&manager);

    // The manager, its container map and the model's getContainerSize are all
    // reached through offsets/slots read out of one build. On another build
    // none of them may be touched: the bound degrades to the hard cap and is
    // explicitly not exact.
    const ContainerScreenController adapter(controller.ptr());
    const bedrocktools::sdk::ContainerBounds bounds = adapter.bounds("container_items");
    assert(bounds.slots == ContainerScreenController::MaxContainerSlots);
    assert(!bounds.exact);

    // Manager close is a vtable slot index; it is not called either, so Auto
    // Close falls back to the launcher instead of jumping into slot 28.
    assert(!adapter.close());
    assert(manager.closeCalls == 0);
    assert(manager.fakeCloseCalls == 0);

    // Item::getMaxDamage is a slot index too: unknown durability instead of a
    // blind call. The stack itself still reads through the signature path.
    const ItemStack stack = adapter.stack("container_items", 0);
    assert(stack.valid());
    assert(stack.count() == 3);
    assert(stack.rawNameId() == "minecraft:dirt");
    assert(stack.maxDamage() == 0);

    // A server/virtual screen has no local block and no trustworthy native
    // bound. The session still runs - the stack accessor and the quick-move
    // are byte-pattern lookups - but under the defensive cap, and the bound is
    // explicitly not proven.
    FakeDimension dimension(reinterpret_cast<void*>(0x1));
    FakePlayer player(&dimension);
    FakeClient client(&player);
    g_client = &client;

    ChestStealerModule unidentified;
    unidentified.onInit();
    unidentified.setMasterEnabled(true);
    bedrocktools::events::ScreenStateEvent serverScreen{
        bedrocktools::events::ScreenKind::Container,
        bedrocktools::events::ScreenPhase::Opened,
        controller.ptr()};
    bedrocktools::events::bus().publish(serverScreen);
    assert(unidentified.m_active);
    assert(unidentified.m_slots == ContainerScreenController::MaxContainerSlots);
    assert(!unidentified.m_boundsExact);   // a cap on our own reads, not a size
    assert(!unidentified.m_sessionIdentified); // no block, so no armor memory
    assert(manager.closeCalls == 0);       // still no offset-derived call
    bedrocktools::events::bus().clear();

    std::cout << "[PASS] unverified build takes no offset-derived path\n";
}

// The case this whole gate exists for: a dedicated server opens the chest
// itself, so no local UseItemOn ever arms a session and the build is not one
// the container offsets were read from. Reading a slot and quick-moving it are
// byte-pattern lookups, so both still work - and that is what V-Client's
// ChestStealer relies on too, having no build gate at all. The difference kept
// here is that the bound stays a declared cap instead of a size inferred from
// the highest occupied slot.
void testServerOpenedChestStealsOnAnUnverifiedBuild() {
    resetGame();
    clearWorld();
    g_gameVersion = "1.26.66.2";
    assert(!bedrocktools::sdk::containerAbiTrusted());

    FakeItem diamond = makeItem();
    FakeScreen screen;
    FakeScreen::current = &screen;
    // Beyond a single chest, to show the walk is not capped at an inferred 27.
    screen.slots[40].set(diamond, "minecraft:diamond", 4);

    FakeManager manager;
    FakeScreenController controller(&manager);

    FakeDimension dimension(reinterpret_cast<void*>(0x1));
    FakePlayer player(&dimension);
    FakeClient client(&player);
    g_client = &client;

    ChestStealerModule module;
    module.onInit();
    module.setMasterEnabled(true);

    // No GameModeActionEvent at all: the screen simply appears.
    bedrocktools::events::ScreenStateEvent opened{
        bedrocktools::events::ScreenKind::Container,
        bedrocktools::events::ScreenPhase::Opened,
        controller.ptr()};
    bedrocktools::events::bus().publish(opened);

    assert(module.m_active);
    assert(module.m_lastRefusal == cheststealer::SessionRefusal::None);
    assert(module.m_slots == ContainerScreenController::MaxContainerSlots);
    assert(!module.m_boundsExact);
    assert(!module.m_sessionIdentified);

    // And it actually takes the stack the server's screen is showing.
    module.m_nextStepAt = {};
    module.step();
    assert((screen.autoPlaceCalls == std::vector<int>{40}));
    assert(module.m_movesRequested == 1);

    module.m_nextStepAt = {};
    module.step();
    assert(module.m_movesApplied == 1);

    // Nothing offset-derived was used to get there.
    assert(manager.closeCalls == 0);
    assert(manager.fakeCloseCalls == 0);
    bedrocktools::events::bus().clear();

    std::cout << "[PASS] server-opened chest steals on an unverified build\n";
}

// The counterpart of the session above: a screen that does not bind the
// container grid at all - a crafting table, an anvil, a trade screen - must
// still be left alone on a build where the manager's collection map may not
// be read. The evidence is the game's own "no such collection" answer, so no
// offset is involved in telling the two apart.
void testUnverifiedBuildLeavesANonContainerScreenAlone() {
    resetGame();
    clearWorld();
    g_gameVersion = "1.26.66.2";
    assert(!bedrocktools::sdk::containerAbiTrusted());

    FakeScreen screen;
    FakeScreen::current = &screen;
    screen.bindsContainer = false; // every lookup yields the missing-collection object

    FakeManager manager;
    FakeScreenController controller(&manager);

    FakeDimension dimension(reinterpret_cast<void*>(0x1));
    FakePlayer player(&dimension);
    FakeClient client(&player);
    g_client = &client;

    ChestStealerModule module;
    module.onInit();
    module.setMasterEnabled(true);
    bedrocktools::events::ScreenStateEvent opened{
        bedrocktools::events::ScreenKind::Container,
        bedrocktools::events::ScreenPhase::Opened,
        controller.ptr()};
    bedrocktools::events::bus().publish(opened);

    assert(!module.m_active);
    assert(module.m_lastRefusal == cheststealer::SessionRefusal::UnverifiedScreenShowsNoContainer);
    assert(screen.autoPlaceCalls.empty()); // nothing was moved on a foreign screen
    bedrocktools::events::bus().clear();

    // An empty container answers exactly like a screen with no grid, and is
    // refused for the same reason. That costs nothing: there is nothing in it.
    screen.bindsContainer = true;
    ChestStealerModule onEmpty;
    onEmpty.onInit();
    onEmpty.setMasterEnabled(true);
    bedrocktools::events::bus().publish(opened);
    assert(!onEmpty.m_active);
    assert(onEmpty.m_lastRefusal == cheststealer::SessionRefusal::UnverifiedScreenShowsNoContainer);
    bedrocktools::events::bus().clear();

    std::cout << "[PASS] unverified build leaves a non-container screen alone\n";
}

void testUnverifiedBuildStillStealsFromAnIdentifiedBlock() {
    resetGame();
    clearWorld();
    g_gameVersion = "1.26.66.2";

    FakeItem dirt = makeItem();
    FakeScreen screen;
    FakeScreen::current = &screen;
    screen.slots[0].set(dirt, "minecraft:dirt", 2);

    // No manager map is usable on this build, so the only bound left is the
    // storage block the player opened - which comes from the world, not from
    // the container UI layout.
    FakeManager manager;
    FakeContainerModel model(27);
    FakeContainerController containerController(&model);
    manager.setCollections({{"container_items", &containerController}});
    FakeScreenController controller(&manager);

    FakeDimension dimension(reinterpret_cast<void*>(0x1));
    FakePlayer player(&dimension);
    FakeClient client(&player);
    g_client = &client;
    const bedrocktools::sdk::BlockPos hopper{4, 70, -2};
    setBlock(hopper, "minecraft:hopper");

    ChestStealerModule module;
    module.onInit();
    module.setMasterEnabled(true);

    bedrocktools::events::GameModeActionEvent action(
        bedrocktools::events::GameModeType::SurvivalMode,
        bedrocktools::events::GameModeAction::UseItemOn,
        nullptr,
        false,
        false,
        &hopper);
    bedrocktools::events::bus().publish(action);
    bedrocktools::events::ScreenStateEvent opened{
        bedrocktools::events::ScreenKind::Container,
        bedrocktools::events::ScreenPhase::Opened,
        controller.ptr()};
    bedrocktools::events::bus().publish(opened);

    assert(module.m_active);
    assert(module.m_slots == 5); // the hopper's own grid, not the model's 27
    assert(module.m_boundsExact);
    assert(module.m_sessionIdentified);

    // The quick-move itself is resolved by signature, not by an offset, so it
    // still runs; only the layout-derived parts were dropped.
    module.m_nextStepAt = {};
    module.step();
    assert((screen.autoPlaceCalls == std::vector<int>{0}));
    assert(manager.closeCalls == 0);

    std::cout << "[PASS] unverified build still steals from an identified block\n";
}

// The Armor Upgrade rule needs the armor the player wears. That read used to
// be gated on the verified build list, which meant the rule compared against
// nothing on any other build: every piece looked like an upgrade and all armor
// was taken - the opposite of what the option asks for. The walk is the one
// the Armor HUD already performs on every build, so it now runs everywhere,
// and the two answers it can give are kept apart: "wearing nothing" allows a
// take, "could not read" does not.
void testArmorUpgradeRuleComparesAgainstWornArmor() {
    resetGame();
    clearWorld();

    // An iron helmet in the container, and a diamond one on the player's head.
    FakeItem ironHelmet = makeItem();
    FakeItem diamondHelmet = makeItem();
    FakeScreen screen;
    FakeScreen::current = &screen;
    screen.slots[0].set(ironHelmet, "minecraft:iron_helmet", 1);

    FakeStack wornDiamond;
    wornDiamond.set(diamondHelmet, "minecraft:diamond_helmet", 1);

    FakeManager manager;
    FakeContainerModel model(27);
    FakeContainerController containerController(&model);
    manager.setCollections({{"container_items", &containerController}});
    FakeScreenController controller(&manager);

    FakeDimension dimension(reinterpret_cast<void*>(0x1));
    FakePlayer player(&dimension);
    FakeClient client(&player);
    g_client = &client;
    const bedrocktools::sdk::BlockPos barrel{9, 64, 9};
    setBlock(barrel, "minecraft:barrel");

    // Each case starts from a clean game: clearWorld() drops the client and
    // the current screen, so both are put back before the case runs.
    const auto prepare = [&](const char* version) {
        resetGame();
        clearWorld();
        g_client = &client;
        FakeScreen::current = &screen;
        setBlock(barrel, "minecraft:barrel");
        screen.autoPlaceCalls.clear();
        screen.slots[0].set(ironHelmet, "minecraft:iron_helmet", 1);
        g_gameVersion = version;
    };

    // Fresh event objects every time: the bus hands the payload to handlers by
    // non-const pointer, so a published event must not be reused.
    const auto openBarrel = [&] {
        bedrocktools::events::GameModeActionEvent action(
            bedrocktools::events::GameModeType::SurvivalMode,
            bedrocktools::events::GameModeAction::UseItemOn,
            nullptr, false, false, &barrel);
        bedrocktools::events::bus().publish(action);
        bedrocktools::events::ScreenStateEvent opened{
            bedrocktools::events::ScreenKind::Container,
            bedrocktools::events::ScreenPhase::Opened,
            controller.ptr()};
        bedrocktools::events::bus().publish(opened);
    };

    // 1. On the build the offsets were read from, a weaker piece is left.
    {
        prepare("1.26.60.4");
        g_wornArmor[0] = wornDiamond.bytes.data();
        ChestStealerModule module;
        module.onInit();
        module.setMasterEnabled(true);
        module.m_armorUpgradeOnly = true;
        openBarrel();
        assert(module.m_active);
        module.m_nextStepAt = {};
        module.step();
        assert(g_equipmentReads > 0);
        assert(module.m_wornArmorKnown);
        assert(screen.autoPlaceCalls.empty()); // iron does not beat diamond
        bedrocktools::events::bus().clear();
    }

    // 2. The same situation on an unverified build. This used to skip the read
    //    and take the iron helmet anyway; now it compares and leaves it.
    {
        prepare("1.26.66.2");
        assert(!bedrocktools::sdk::containerAbiTrusted());
        g_wornArmor[0] = wornDiamond.bytes.data();
        ChestStealerModule module;
        module.onInit();
        module.setMasterEnabled(true);
        module.m_armorUpgradeOnly = true;
        openBarrel();
        assert(module.m_active);
        module.m_nextStepAt = {};
        module.step();
        assert(g_equipmentReads > 0); // the walk is no longer skipped
        assert(module.m_wornArmorKnown);
        assert(screen.autoPlaceCalls.empty());
        bedrocktools::events::bus().clear();
    }

    // 3. Wearing nothing is a read answer, so the piece is an upgrade and is
    //    taken. This is what keeps the rule from blocking an empty slot.
    {
        prepare("1.26.66.2");
        ChestStealerModule module;
        module.onInit();
        module.setMasterEnabled(true);
        module.m_armorUpgradeOnly = true;
        openBarrel();
        module.m_nextStepAt = {};
        module.step();
        assert(module.m_wornArmorKnown);
        assert((screen.autoPlaceCalls == std::vector<int>{0}));
        bedrocktools::events::bus().clear();
    }

    // 4. An armor container that cannot be read is not an empty one. The rule
    //    asks for upgrades only and nothing can be shown to be one, so the
    //    piece stays instead of all armor being taken.
    {
        prepare("1.26.66.2");
        g_wornArmorReadable = false;
        ChestStealerModule module;
        module.onInit();
        module.setMasterEnabled(true);
        module.m_armorUpgradeOnly = true;
        openBarrel();
        module.m_nextStepAt = {};
        module.step();
        assert(!module.m_wornArmorKnown);
        assert(screen.autoPlaceCalls.empty());
        bedrocktools::events::bus().clear();
    }

    // 5. With the rule off, the read is not performed at all and the piece is
    //    taken as before - an unreadable armor container cannot block a take
    //    nobody asked to gate.
    {
        prepare("1.26.66.2");
        g_wornArmorReadable = false;
        ChestStealerModule module;
        module.onInit();
        module.setMasterEnabled(true);
        module.m_armorUpgradeOnly = false;
        openBarrel();
        module.m_nextStepAt = {};
        module.step();
        assert(g_equipmentReads == 0);
        assert((screen.autoPlaceCalls == std::vector<int>{0}));
        bedrocktools::events::bus().clear();
    }

    std::cout << "[PASS] armor upgrade rule compares against worn armor\n";
}

// A refused container screen used to leave no trace at all, so "ChestStealer
// does nothing on servers" could not be told apart from a module that never
// received the screen event. Every gate now names itself; the log macro
// compiles away off Android, so the recorded reason is what is asserted here.
void testRefusedScreensNameTheGateThatFired() {
    resetGame();
    clearWorld();

    FakeItem dirt = makeItem();
    FakeScreen screen;
    FakeScreen::current = &screen;
    // Deep enough that the container never empties while the counters below
    // are read, so no auto-close path resets them mid-assertion.
    screen.slots[0].set(dirt, "minecraft:dirt", 5);

    FakeManager manager;
    FakeContainerModel model(27);
    FakeContainerController containerController(&model);
    manager.setCollections({{"container_items", &containerController}});
    FakeScreenController controller(&manager);

    FakeDimension dimension(reinterpret_cast<void*>(0x1));
    FakePlayer player(&dimension);
    FakeClient client(&player);
    g_client = &client;

    bedrocktools::events::ScreenStateEvent opened{
        bedrocktools::events::ScreenKind::Container,
        bedrocktools::events::ScreenPhase::Opened,
        controller.ptr()};

    // 1. The module is off: the screen is turned away and says so.
    {
        g_gameVersion = "1.26.60.4";
        ChestStealerModule module;
        module.onInit();
        module.setMasterEnabled(false);
        bedrocktools::events::bus().publish(opened);
        assert(!module.m_active);
        assert(module.m_lastRefusal == cheststealer::SessionRefusal::ModuleDisabled);
        bedrocktools::events::bus().clear();
    }

    // 2. A screen event with no controller.
    {
        g_gameVersion = "1.26.60.4";
        ChestStealerModule module;
        module.onInit();
        module.setMasterEnabled(true);
        bedrocktools::events::ScreenStateEvent headless{
            bedrocktools::events::ScreenKind::Container,
            bedrocktools::events::ScreenPhase::Opened,
            nullptr};
        bedrocktools::events::bus().publish(headless);
        assert(!module.m_active);
        assert(module.m_lastRefusal == cheststealer::SessionRefusal::NoController);
        bedrocktools::events::bus().clear();
    }

    // 3. A screen on an unverified build that shows no container grid. The
    //    server-opened chest that does show one is covered separately; this is
    //    the screen that is genuinely not a container.
    {
        g_gameVersion = "1.26.66.2";
        assert(!bedrocktools::sdk::containerAbiTrusted());
        screen.bindsContainer = false;
        ChestStealerModule module;
        module.onInit();
        module.setMasterEnabled(true);
        bedrocktools::events::bus().publish(opened);
        assert(!module.m_active);
        assert(module.m_lastRefusal ==
               cheststealer::SessionRefusal::UnverifiedScreenShowsNoContainer);
        screen.bindsContainer = true;
        bedrocktools::events::bus().clear();
    }

    // 4. The same screen on the verified build does start a session, and the
    //    reason is cleared rather than left behind from an earlier refusal.
    {
        g_gameVersion = "1.26.60.4";
        ChestStealerModule module;
        module.onInit();
        module.setMasterEnabled(true);
        module.m_lastRefusal = cheststealer::SessionRefusal::ModuleDisabled;
        bedrocktools::events::bus().publish(opened);
        assert(module.m_active);
        assert(module.m_lastRefusal == cheststealer::SessionRefusal::None);

        // A second screen while that session runs is refused as such.
        bedrocktools::events::bus().publish(opened);
        assert(module.m_lastRefusal == cheststealer::SessionRefusal::SessionActive);

        // The move counters separate "the module never ran" from "the container
        // refused every move". A requested move is only counted as applied
        // once the next look at the container shows it actually happened.
        module.m_nextStepAt = {};
        module.step();
        assert(module.m_movesRequested == 1);
        assert(module.m_movesApplied == 0); // still in flight, not yet judged

        module.m_nextStepAt = {};
        module.step();
        assert(module.m_movesApplied == 1); // the container applied it
        assert(module.m_movesRequested == 2);

        // A container that keeps its stack raises the request count and leaves
        // the applied count where it is - the shape a server refusing the
        // transfers leaves in the log.
        screen.autoPlaceSucceeds = false;
        module.m_nextStepAt = {};
        module.step();
        assert(module.m_movesRequested == 3);
        assert(module.m_movesApplied == 2);
        module.m_nextStepAt = {};
        module.step();
        assert(module.m_movesApplied == 2); // nothing moved this time
        screen.autoPlaceSucceeds = true;
        bedrocktools::events::bus().clear();
    }

    // Every reason has a description, and none of them is the fallback.
    const cheststealer::SessionRefusal kAllReasons[] = {
        cheststealer::SessionRefusal::None,
        cheststealer::SessionRefusal::ModuleDisabled,
        cheststealer::SessionRefusal::SessionActive,
        cheststealer::SessionRefusal::NoController,
        cheststealer::SessionRefusal::ScreenIsNotTheArmedBlock,
        cheststealer::SessionRefusal::UnverifiedScreenShowsNoContainer,
        cheststealer::SessionRefusal::ManagerHasNoContainer,
        cheststealer::SessionRefusal::EmptyBound,
    };
    for (const cheststealer::SessionRefusal reason : kAllReasons) {
        const char* text = cheststealer::describeRefusal(reason);
        assert(text != nullptr && *text != '\0');
        assert(std::string(text) != "unknown");
    }

    std::cout << "[PASS] refused screens name the gate that fired\n";
}

} // namespace

// ---------------------------------------------------------------------------
// On-screen keycap
// ---------------------------------------------------------------------------
// The module has no overlay of its own, so without this button the only way
// to switch it off before opening a chest is to leave the world and open the
// mod menu.

void testScreenToggleButton() {
    bedrocktools::events::bus().clear();
    auto& registry = pl::modmenu::fakeButtons();
    registry.reset();

    ChestStealerModule mod;
    mod.moduleId = "cheststealer.ChestStealer";
    // onInit() is what claims the module pointer the click handler goes
    // through, so the button is dead until the module is initialized.
    mod.onInit();

    // Registered as soon as the launcher has the module, showing "off".
    mod.onMenuRegistered();
    const auto* button = registry.find("cheststealer_toggle");
    assert(button != nullptr);
    assert(mod.screenButtonRegistered());
    assert(button->moduleId == "cheststealer.ChestStealer");
    assert(button->icon.find("#D0D0D0") != std::string::npos);
    assert(button->icon.find("#7CFF7C") == std::string::npos);

    // A tap switches the module on and repaints the keycap green.
    assert(registry.fire("cheststealer_toggle"));
    assert(mod.masterEnabled);
    assert(mod.enabled);
    assert(registry.find("cheststealer_toggle")->icon.find("#7CFF7C") != std::string::npos);

    // Tapping again switches it back off.
    assert(registry.fire("cheststealer_toggle"));
    assert(!mod.masterEnabled);
    assert(!mod.enabled);
    assert(registry.find("cheststealer_toggle")->icon.find("#D0D0D0") != std::string::npos);

    // Toggling from the mod menu instead of the button keeps the keycap
    // honest: a Toggle-behaviour button could not do this, because the
    // launcher owns that state and offers no way to push one into it.
    mod.setMasterEnabled(true);
    assert(registry.find("cheststealer_toggle")->icon.find("#7CFF7C") != std::string::npos);
    mod.setMasterEnabled(false);
    assert(registry.find("cheststealer_toggle")->icon.find("#D0D0D0") != std::string::npos);

    // Re-applying an unchanged state does not churn the launcher's registry.
    const int registered = registry.registerCount["cheststealer_toggle"];
    mod.syncScreenButton();
    mod.syncScreenButton();
    assert(registry.registerCount["cheststealer_toggle"] == registered);

    // Switching the setting off removes the button, and the choice persists.
    assert(mod.onMenuConfigChanged("showScreenButton", "false"));
    assert(!registry.has("cheststealer_toggle"));
    assert(!mod.screenButtonRegistered());

    nlohmann::json saved;
    mod.saveConfig(saved);
    assert(saved.contains("showScreenButton"));
    assert(saved["showScreenButton"].get<bool>() == false);

    // An old config written before the button existed must not lose it: the
    // default stays on, the way every other pack's button behaves.
    nlohmann::json legacy = saved;
    legacy.erase("showScreenButton");
    {
        ChestStealerModule upgraded;
        upgraded.moduleId = "cheststealer.ChestStealer";
        upgraded.onInit();
        upgraded.loadConfig(legacy);
        assert(registry.has("cheststealer_toggle"));
    }

    registry.reset();
    bedrocktools::events::bus().clear();
    std::cout << "  ok   on-screen keycap registers, follows the module and can be hidden" << std::endl;
}

int main() {
    bedrocktools::events::bus().clear();
    testAdapterStackAbiAndBounds();
    testAdapterAutoPlaceAndCloseGuards();
    testArmorPolicyAndClassification();
    testCategoryFiltersAndStorageRules();
    testConfigMigrationAndPersistence();
    testLocalIdentificationAndBoundedSession();
    testAutoCloseUsesManagerThenGatedKeyFallback();
    testBoundedStealMovesAndRefusal();
    testUnverifiedBuildTakesNoOffsetDerivedPath();
    testServerOpenedChestStealsOnAnUnverifiedBuild();
    testUnverifiedBuildLeavesANonContainerScreenAlone();
    testUnverifiedBuildStillStealsFromAnIdentifiedBlock();
    testArmorUpgradeRuleComparesAgainstWornArmor();
    testRefusedScreensNameTheGateThatFired();
    testScreenToggleButton();
    bedrocktools::events::bus().clear();
    std::cout << "All ChestStealer host tests passed\n";
    return 0;
}
