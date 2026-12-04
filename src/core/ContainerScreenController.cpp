#include <bedrocktools/sdk/client/ContainerScreenController.hpp>

#include <bedrocktools/sdk/GameBuild.hpp>
#include <bedrocktools/sdk/Memory.hpp>
#include <bedrocktools/sdk/Offsets.hpp>
#include <bedrocktools/sdk/SafeMemory.hpp>
#include <pl/memory/Vtable.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <string_view>

namespace bedrocktools::sdk {
namespace {

namespace off = bedrocktools::sdk::offsets;
namespace mem = bedrocktools::sdk::safemem;

constexpr const char* kMinecraftLibrary = mem::kGameLibrary;
constexpr std::size_t kMaxManagerCollections = 64;
constexpr std::size_t kMaxCollectionNameLength = 64;

// ItemStackBase::getRawNameId returns std::string by value. The other two
// entry points return references; at the ABI level a C++ reference is the
// address of the referenced object. Keeping the pointer-return spelling makes
// the native ABI explicit and avoids constructing a second game-owned object.
using GetRawNameIdFn = std::string (*)(const void*);
using GetDamageValueFn = short (*)(const void*);
using GetItemStackFn = const void* (*)(void*, const std::string&, int);
using HandleAutoPlaceFn = void (*)(void*, int, const std::string&, int);

using mem::plausibleAddress;
using mem::untag;

// A deduced code pointer is only ever called when it is an executable address
// of the game library. On a build this SDK was not derived from, a vtable slot
// points at something else - refusing the call is what keeps opening a chest
// from taking the game down.
bool callableGameFunction(const void* function) noexcept {
    return mem::isGameCode(function);
}

template <class T>
T resolved(bedrocktools::memory::SignatureId id) {
    const auto address = bedrocktools::memory::resolve(id);
    if (address == 0) return nullptr;
    if (!callableGameFunction(reinterpret_cast<const void*>(address))) return nullptr;
    return reinterpret_cast<T>(address);
}

template <class T>
bool readNative(const void* base, std::size_t offset, T& out) noexcept {
    return mem::read(base, offset, out);
}

bool readNativeBytes(const void* source, void* destination, std::size_t size) noexcept {
    return mem::readBytes(source, destination, size);
}

bool readLibcxxString(const void* address, std::string& out) {
    return mem::readStdString(address, out, kMaxCollectionNameLength);
}

// Reads the vtable entry `slot` of `object` without calling it, and only
// returns an address that is executable game code.
void* vtableFunction(const void* object, std::size_t slot) noexcept {
    void** vtable = nullptr;
    if (!readNative(object, 0, vtable) || !plausibleAddress(vtable, sizeof(void*))) return nullptr;
    void* function = nullptr;
    if (!readNative(vtable, slot * sizeof(void*), function)) return nullptr;
    if (!callableGameFunction(function)) return nullptr;
    return function;
}

// True when `function` is the implementation the named class's own vtable
// carries for that slot. When the RTTI symbol is not available the answer is
// `unknownResult`: the caller decides whether an unverifiable slot may still
// be used.
bool matchesClassVtable(const char* mangledClassName, std::size_t slot, const void* function,
                        bool unknownResult) {
    const std::uintptr_t declared =
        pl::memory::resolveVtableFunction(mangledClassName, slot, kMinecraftLibrary);
    if (declared == 0) return unknownResult;
    return untag(function) == (declared & mem::kAddressTagMask);
}

const void* itemOf(const void* stack) {
    const void* counter = nullptr;
    if (!readNative(stack, off::Inventory::ItemStackItemCounter, counter) || !counter) return nullptr;
    const void* item = nullptr;
    if (!readNative(counter, off::ShulkerPreview::SharedCounterPointer, item) || !item) return nullptr;
    return item;
}

short callMaxDamage(const void* item) {
    if (!item) return 0;
    // Item::getMaxDamage is reached through a vtable index, which only means
    // that function on the build this SDK was derived from. On any other build
    // the caller gets 0 (unknown durability) instead of a jump into whatever
    // slot 37 holds there.
    if (!containerAbiTrusted()) return 0;
    void* function = vtableFunction(item, off::VTable::ItemGetMaxDamage);
    if (!function) return 0;
    const auto getMaxDamage = reinterpret_cast<short (*)(const void*)>(function);
    return getMaxDamage(item);
}

// The 1.26.60.X project offsets for the manager's
// std::unordered_map<std::string, std::shared_ptr<ContainerController>>.
enum class ManagerState {
    Unavailable,  // no controller/manager pointer
    MapUnreadable,
    MissingCollection,
    Present,
};

struct ManagerInfo {
    ManagerState state = ManagerState::Unavailable;
    void* manager = nullptr;
    void* controller = nullptr;
};

void* managerPointer(void* screenController) {
    // +0xE80 is a field offset read out of one build's
    // ContainerScreenController::onLeave. On another build that word is some
    // other member, and everything derived from it (the container map, the
    // model, the close virtual) would be nonsense.
    if (!containerAbiTrusted()) return nullptr;
    void* manager = nullptr;
    if (!readNative(screenController, off::Inventory::ContainerScreenControllerManager, manager) ||
        !plausibleAddress(manager, sizeof(void*))) {
        return nullptr;
    }
    void* vtable = nullptr;
    if (!readNative(manager, 0, vtable) || !plausibleAddress(vtable, sizeof(void*))) return nullptr;
    return manager;
}

ManagerInfo inspectManager(void* screenController, std::string_view collection) {
    ManagerInfo info;
    info.manager = managerPointer(screenController);
    if (!info.manager) return info;

    std::size_t mapSize = 0;
    void* node = nullptr;
    if (!readNative(info.manager, off::Inventory::ContainerManagerControllerContainersSize, mapSize) ||
        !readNative(info.manager, off::Inventory::ContainerManagerControllerContainersFirstNode, node)) {
        info.state = ManagerState::MapUnreadable;
        return info;
    }
    if (mapSize == 0 || mapSize > kMaxManagerCollections || !plausibleAddress(node, sizeof(void*))) {
        info.state = mapSize == 0 ? ManagerState::MissingCollection : ManagerState::MapUnreadable;
        return info;
    }

    for (std::size_t visited = 0; visited < mapSize; ++visited) {
        if (!plausibleAddress(node, sizeof(void*))) {
            info.state = ManagerState::MapUnreadable;
            return info;
        }
        void* next = nullptr;
        void* controller = nullptr;
        std::string key;
        if (!readNative(node, off::Inventory::ContainerMapNodeNext, next) ||
            !readNative(node, off::Inventory::ContainerMapNodeControllerPtr, controller) ||
            !readLibcxxString(static_cast<const std::byte*>(node) + off::Inventory::ContainerMapNodeKey,
                              key)) {
            info.state = ManagerState::MapUnreadable;
            return info;
        }
        if (key == collection) {
            if (!plausibleAddress(controller, sizeof(void*))) {
                info.state = ManagerState::MapUnreadable;
                return info;
            }
            info.controller = controller;
            info.state = ManagerState::Present;
            return info;
        }
        node = next;
    }

    info.state = ManagerState::MissingCollection;
    return info;
}

// ContainerController holds a weak_ptr<ContainerModel> at offset 0, whose
// first word is the model pointer in the libc++ layout. ContainerModel's
// virtual order (ContainerContentChangeListener first, then its own declared
// virtuals) puts getContainerSize() at vtable slot 5.
constexpr std::size_t kContainerModelGetContainerSize = 5;
constexpr std::size_t kMaxPlausibleContainerSlots = ContainerScreenController::MaxContainerSlots;

int modelContainerSize(void* containerController) {
    if (!containerAbiTrusted()) return 0;
    void* model = nullptr;
    if (!readNative(containerController, 0, model) || !plausibleAddress(model, sizeof(void*))) return 0;
    void* function = vtableFunction(model, kContainerModelGetContainerSize);
    if (!function) return 0;
    // Slot 5 is derived from ContainerModel's declared virtual order, not from
    // a symbol. Only call it when the model really is a ContainerModel (or a
    // class that inherits that very implementation); a derived override needs
    // its own review before being invoked blind.
    if (!matchesClassVtable("14ContainerModel", kContainerModelGetContainerSize, function, false)) {
        return 0;
    }
    const auto getContainerSize = reinterpret_cast<int (*)(const void*)>(function);
    const int size = getContainerSize(model);
    if (size <= 0 || size > static_cast<int>(kMaxPlausibleContainerSlots)) return 0;
    return size;
}

bool closeManager(void* manager) {
    if (!containerAbiTrusted()) return false;
    void* function = vtableFunction(manager, off::VTable::ContainerManagerControllerCloseContainers);
    if (!function) return false;

    // If the RTTI symbol for the common base vtable is available, only call a
    // closeContainers implementation shared with it. A derived override needs
    // its own ABI review instead of being invoked blind. Without the symbol
    // the slot index is all there is, and it is only trusted on a build whose
    // vtable layout was actually read.
    if (!matchesClassVtable("26ContainerManagerController",
                            off::VTable::ContainerManagerControllerCloseContainers, function,
                            true)) {
        return false;
    }

    const auto closeContainers = reinterpret_cast<void (*)(void*)>(function);
    closeContainers(manager);
    return true;
}

} // namespace

bool ItemStack::empty() const {
    if (!m_stack) return true;
    std::uint8_t count = 0;
    std::uint8_t valid = 0;
    if (!readNative(m_stack, off::Inventory::ItemStackCount, count) ||
        !readNative(m_stack, off::Inventory::ItemStackValid, valid)) {
        return true;
    }
    return count == 0 || valid == 0 || itemOf(m_stack) == nullptr;
}

int ItemStack::count() const {
    if (empty()) return 0;
    std::uint8_t count = 0;
    return readNative(m_stack, off::Inventory::ItemStackCount, count) ? count : 0;
}

std::string ItemStack::rawNameId() const {
    if (empty()) return {};
    const auto getRawNameId = resolved<GetRawNameIdFn>(
        bedrocktools::memory::SignatureId::ItemStackBaseGetRawNameId);
    if (!getRawNameId) return {};
    std::string name = getRawNameId(m_stack);
    if (name.empty() || name.size() > kMaxCollectionNameLength) return {};
    return name;
}

int ItemStack::maxDamage() const {
    if (empty()) return 0;
    return std::max(0, static_cast<int>(callMaxDamage(itemOf(m_stack))));
}

int ItemStack::damage() const {
    if (empty()) return 0;
    const auto getDamageValue = resolved<GetDamageValueFn>(
        bedrocktools::memory::SignatureId::ItemStackBaseGetDamageValue);
    if (!getDamageValue) return 0;
    return std::max(0, static_cast<int>(getDamageValue(m_stack)));
}

bool ItemStack::isBlock() const {
    if (empty()) return false;
    // ItemStackBase: +0x08 WeakPtr<Item>, +0x10 mUserData,
    // +0x18 const Block* mBlock on the supported ARM64 client.
    const void* block = nullptr;
    return readNative(m_stack, 0x18, block) && block != nullptr;
}

bool ContainerScreenController::available() {
    return bedrocktools::memory::resolve(
               bedrocktools::memory::SignatureId::ContainerScreenControllerGetItemStack) != 0 &&
           bedrocktools::memory::resolve(
               bedrocktools::memory::SignatureId::ContainerScreenControllerHandleAutoPlace) != 0;
}

ItemStack ContainerScreenController::stack(const std::string& collection, int slot) const {
    if (!m_controller || slot < 0 || slot >= MaxContainerSlots) return {};
    const auto getItemStack = resolved<GetItemStackFn>(
        bedrocktools::memory::SignatureId::ContainerScreenControllerGetItemStack);
    if (!getItemStack) return {};
    const void* nativeStack = getItemStack(m_controller, collection, slot);
    if (!nativeStack) return {};
    return ItemStack(nativeStack);
}

bool ContainerScreenController::autoPlace(const std::string& collection, int slot) const {
    if (!m_controller || slot < 0 || slot >= MaxContainerSlots) return false;
    // A understood manager map with no such collection is the unsafe path
    // AutoArmor avoids: reject it instead of calling into missing storage.
    const ContainerBounds bound = bounds(collection);
    if (bound.exact && (bound.slots == 0 || slot >= bound.slots)) return false;
    const auto handleAutoPlace = resolved<HandleAutoPlaceFn>(
        bedrocktools::memory::SignatureId::ContainerScreenControllerHandleAutoPlace);
    if (!handleAutoPlace) return false;
    // The game's own shift-click passes the largest amount so the whole stack
    // moves (see ContainerScreenController::_handleAutoPlace call sites).
    handleAutoPlace(m_controller, 0x7fffffff, collection, slot);
    return true;
}

ContainerBounds ContainerScreenController::bounds(const std::string& collection) const {
    if (!m_controller) return {};

    const ManagerInfo manager = inspectManager(m_controller, collection);
    if (manager.state == ManagerState::Present) {
        const int size = modelContainerSize(manager.controller);
        if (size > 0) return {size, true};
        // The UI collection exists but its model/ABI is not readable. Keep a
        // hard cap and report that the bound is not proven.
        return {MaxContainerSlots, false};
    }
    if (manager.state == ManagerState::MissingCollection) {
        // The manager map was understood and has no such collection: calling
        // into it would be the crash path AutoArmor explicitly avoids.
        return {0, true};
    }

    // No validated manager, or a map we could not read (for example a
    // server/virtual screen with a different implementation). Do not infer a
    // size from occupied slots: leave the hard cap and report unknown.
    return {MaxContainerSlots, false};
}

bool ContainerScreenController::close() const {
    if (!m_controller) return false;
    const ManagerInfo manager = inspectManager(m_controller, ContainerCollection);
    if (manager.state != ManagerState::Present || !manager.manager) return false;
    return closeManager(manager.manager);
}

} // namespace bedrocktools::sdk
