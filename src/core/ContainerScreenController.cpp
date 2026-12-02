#include <bedrocktools/sdk/client/ContainerScreenController.hpp>

#include <bedrocktools/sdk/Memory.hpp>
#include <bedrocktools/sdk/Offsets.hpp>
#include <pl/memory/Vtable.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <string_view>

#if defined(__linux__) || defined(__ANDROID__)
#include <sys/syscall.h>
#include <sys/uio.h>
#include <unistd.h>
#endif

namespace bedrocktools::sdk {
namespace {

namespace off = bedrocktools::sdk::offsets;

constexpr const char* kMinecraftLibrary = "libminecraftpe.so";
// Strip ARM64 TBI / MTE tag bits before validating a pointer.
constexpr std::uintptr_t kAddressTagMask = 0x00FFFFFFFFFFFFFFULL;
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

template <class T>
T resolved(bedrocktools::memory::SignatureId id) {
    const auto address = bedrocktools::memory::resolve(id);
    return address ? reinterpret_cast<T>(address) : nullptr;
}

std::uintptr_t untag(const void* pointer) noexcept {
    return reinterpret_cast<std::uintptr_t>(pointer) & kAddressTagMask;
}

bool plausibleAddress(const void* pointer, std::size_t alignment = 1) noexcept {
    const std::uintptr_t address = untag(pointer);
    return address >= 0x10000ULL && (address % alignment) == 0;
}

// Reads from the game process without turning a stale/garbage pointer into a
// host SIGSEGV. The other modules use the same self-process read primitive for
// validated offsets; the fallback keeps host tests portable.
template <class T>
bool readNative(const void* base, std::size_t offset, T& out) noexcept {
    if (!plausibleAddress(base, alignof(T))) return false;
    const auto* address = reinterpret_cast<const std::byte*>(base) + offset;
#if defined(__linux__) || defined(__ANDROID__)
    iovec local{&out, sizeof(T)};
    iovec remote{const_cast<std::byte*>(address), sizeof(T)};
    const long result = ::syscall(__NR_process_vm_readv, ::getpid(), &local, 1, &remote, 1, 0L);
    return result == static_cast<long>(sizeof(T));
#else
    if (!plausibleAddress(address, alignof(T))) return false;
    std::memcpy(&out, address, sizeof(T));
    return true;
#endif
}

bool readNativeBytes(const void* source, void* destination, std::size_t size) noexcept {
    if (size == 0) return true;
    if (!plausibleAddress(source) || !destination) return false;
#if defined(__linux__) || defined(__ANDROID__)
    iovec local{destination, size};
    iovec remote{const_cast<void*>(source), size};
    const long result = ::syscall(__NR_process_vm_readv, ::getpid(), &local, 1, &remote, 1, 0L);
    return result == static_cast<long>(size);
#else
    std::memcpy(destination, source, size);
    return true;
#endif
}

// Reads the game's libc++ std::string (24 bytes) without taking ownership and
// without calling an allocator in the game. The game only receives references
// to its own strings; this decoder is used for manager map keys.
bool readLibcxxString(const void* address, std::string& out) {
    out.clear();
    std::array<std::uint8_t, 24> raw{};
    if (!readNativeBytes(address, raw.data(), raw.size())) return false;

    const char* data = nullptr;
    std::size_t length = 0;
    std::array<char, kMaxCollectionNameLength> buffer{};
    if ((raw[0] & 1u) == 0u) {
        length = static_cast<std::size_t>(raw[0] >> 1);
        if (length > 22) return false;
        data = reinterpret_cast<const char*>(raw.data() + 1);
    } else {
        std::uint64_t longLength = 0;
        std::uint64_t pointer = 0;
        std::memcpy(&longLength, raw.data() + 8, sizeof(longLength));
        std::memcpy(&pointer, raw.data() + 16, sizeof(pointer));
        if (longLength == 0 || longLength > kMaxCollectionNameLength) return false;
        if (!readNativeBytes(reinterpret_cast<const void*>(pointer), buffer.data(), longLength)) {
            return false;
        }
        length = static_cast<std::size_t>(longLength);
        data = buffer.data();
    }

    for (std::size_t index = 0; index < length; ++index) {
        const auto character = static_cast<unsigned char>(data[index]);
        if (character < 0x20u || character >= 0x7Fu) return false;
    }
    out.assign(data, length);
    return true;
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
    void** vtable = nullptr;
    if (!readNative(item, 0, vtable) || !plausibleAddress(vtable, sizeof(void*))) return 0;
    void* function = nullptr;
    if (!readNative(vtable, off::VTable::ItemGetMaxDamage * sizeof(void*), function) ||
        !plausibleAddress(function)) {
        return 0;
    }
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
    void* model = nullptr;
    if (!readNative(containerController, 0, model) || !plausibleAddress(model, sizeof(void*))) return 0;
    void* vtable = nullptr;
    if (!readNative(model, 0, vtable) || !plausibleAddress(vtable, sizeof(void*))) return 0;
    void* function = nullptr;
    if (!readNative(vtable, kContainerModelGetContainerSize * sizeof(void*), function) ||
        !plausibleAddress(function)) {
        return 0;
    }
    const auto getContainerSize = reinterpret_cast<int (*)(const void*)>(function);
    const int size = getContainerSize(model);
    if (size <= 0 || size > static_cast<int>(kMaxPlausibleContainerSlots)) return 0;
    return size;
}

bool closeManager(void* manager) {
    void* vtable = nullptr;
    if (!readNative(manager, 0, vtable) || !plausibleAddress(vtable, sizeof(void*))) return false;
    void* function = nullptr;
    if (!readNative(vtable, off::VTable::ContainerManagerControllerCloseContainers * sizeof(void*),
                   function) ||
        !plausibleAddress(function)) {
        return false;
    }

    // If the RTTI symbol for the common base vtable is available, only call a
    // closeContainers implementation shared with it. A derived override needs
    // its own ABI review instead of being invoked blind.
    const std::uintptr_t baseClose = pl::memory::resolveVtableFunction(
        "26ContainerManagerController",
        off::VTable::ContainerManagerControllerCloseContainers,
        kMinecraftLibrary);
    if (baseClose != 0 && untag(function) != (baseClose & kAddressTagMask)) return false;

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
