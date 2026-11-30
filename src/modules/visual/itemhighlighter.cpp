#include "itemhighlighter.hpp"

#include "core/GameHooks.hpp"
#include "core/memory/Hooks.hpp"
#include <bedrocktools/events/ContainerSlotSelectedEvent.hpp>
#include <bedrocktools/events/EventBus.hpp>
#include <bedrocktools/events/LocalPlayerTickEvent.hpp>
#include <bedrocktools/events/ScreenStateEvent.hpp>
#include <bedrocktools/memory/Signatures.hpp>
#include <bedrocktools/sdk/Offsets.hpp>
#include <pl/memory/Vtable.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace {

namespace offsets = bedrocktools::sdk::offsets;
namespace ih = bedrocktools::itemhighlighter;

constexpr const char* kMinecraftLibrary = "libminecraftpe.so";
// Strip ARM64 TBI / Android Scudo / MTE pointer tag bits [63:56].
constexpr std::uintptr_t kTbiAddressMask = 0x00FFFFFFFFFFFFFFULL;
constexpr std::size_t kMaxContainerSlots = 64;
constexpr std::size_t kMaxCapturedSlotsPerContext = 64;
constexpr std::size_t kMaxTrackedContexts = 8;

// Verified BL instruction offsets inside InventoryItemRenderer::_render (0x9A25EE8)
// and PropertyBag::getString (0x891203C) in libminecraftpe.so 1.26.60.X.
constexpr std::size_t kRenderInternalBlJsonIsNull = 0x5C;
constexpr std::size_t kRenderInternalBlJsonIsObject = 0x6C;
constexpr std::size_t kRenderInternalBlJsonMember = 0x80;
constexpr std::size_t kRenderInternalBlPropBagGetString = 0x100;
constexpr std::size_t kRenderInternalBlJsonIsInt = 0x494;
constexpr std::size_t kRenderInternalBlJsonIsUInt = 0x4A0;
constexpr std::size_t kRenderInternalBlJsonAsInt = 0x4B0;
constexpr std::size_t kPropBagGetStringBlJsonIsString = 0x58;
constexpr std::size_t kPropBagGetStringBlJsonAsString = 0x80;

struct RectangleArea {
    float x0;
    float x1;
    float y0;
    float y1;
};

struct UiColor {
    float r;
    float g;
    float b;
    float a;
};

class FlushHashedString {
public:
    std::uint64_t hash;
    std::string value;
    mutable const FlushHashedString* lastMatch;

    explicit FlushHashedString(const char* text)
        : hash(computeHash(text ? std::string_view(text) : std::string_view())),
          value(text ? text : ""),
          lastMatch(nullptr) {}

private:
    static std::uint64_t computeHash(std::string_view text) {
        if (text.empty()) return 0;
        constexpr std::uint64_t offset = 0xCBF29CE484222325ULL;
        constexpr std::uint64_t prime = 0x100000001B3ULL;
        std::uint64_t result = offset;
        for (char c : text) {
            result = static_cast<std::uint64_t>(static_cast<unsigned char>(c)) ^ (prime * result);
        }
        return result;
    }
};

struct NbtTreeKey {
    const char* data;
    std::size_t len;
};

struct NativeSlotData {
    std::string collection;
    int index;
};

struct SelectedSlotInfo {
    const NativeSlotData* slot;
    int amount;
};

#ifdef __ANDROID__
static_assert(sizeof(std::string) == 0x18);
static_assert(offsetof(NativeSlotData, index) == 0x18);
static_assert(sizeof(SelectedSlotInfo) == 0x10);
#endif

// Scoped reset of ScreenContext shader color to opaque white so fillRectangle
// is never tinted by leftover UI color state.
class ScopedShaderColor {
public:
    explicit ScopedShaderColor(void* screenContext) {
        if (!isValidPtr(screenContext)) return;
        std::byte* holder = nullptr;
        std::memcpy(&holder,
            static_cast<const std::byte*>(screenContext) + offsets::ScreenContext::mColorHolder,
            sizeof(holder));
        if (!isValidPtr(holder)) return;
        mHolder = holder;
        std::memcpy(mSaved.data(), mHolder, sizeof(mSaved));
        static constexpr std::array<float, 4> kWhite{1.0f, 1.0f, 1.0f, 1.0f};
        std::memcpy(mHolder, kWhite.data(), sizeof(kWhite));
        markDirty();
    }

    ~ScopedShaderColor() {
        if (!mHolder) return;
        std::memcpy(mHolder, mSaved.data(), sizeof(mSaved));
        markDirty();
    }

    explicit operator bool() const noexcept { return mHolder != nullptr; }
    ScopedShaderColor(const ScopedShaderColor&) = delete;
    ScopedShaderColor& operator=(const ScopedShaderColor&) = delete;

private:
    static bool isValidPtr(const void* ptr) noexcept {
        return (reinterpret_cast<std::uintptr_t>(ptr) & kTbiAddressMask) >= 0x10000ULL;
    }

    void markDirty() {
        mHolder[offsets::ShaderColor::mDirty] = std::byte{1};
    }

    std::byte* mHolder = nullptr;
    std::array<float, 4> mSaved{};
};

using CustomRendererRenderFn = void (*)(void*, void*, void*, void*, int);
using UiRenderContextFinishFn = void (*)(void*);
using RenderHoverBoxFn = void (*)(void*, void*, void*, void*, float);
using HandleSelectSlotFn = void (*)(void*, const std::string&, int);
using HandleAutoPlaceFn = void (*)(void*, int, const std::string&, int);
using GetSelectedSlotInfoFn = SelectedSlotInfo (*)(const void*);
using NbtTreeFindFn = void* (*)(void*, const NbtTreeKey*);
using ItemStackBaseGetRawNameIdFn = std::string (*)(void*);

using JsonIsBoolFn = bool (*)(const void*);
using JsonMemberFn = const void* (*)(const void*, const char*);
using JsonAsIntFn = int (*)(const void*, int);
using JsonAsCStringFn = const char* (*)(const void*);
using JsonAsStringFn = std::string (*)(const void*, const std::string&);
using PropBagGetStringFn = std::string (*)(const void*, const char*, std::size_t, const std::string&);

struct JsonApi {
    JsonIsBoolFn isNull = nullptr;
    JsonIsBoolFn isObject = nullptr;
    JsonMemberFn member = nullptr;
    JsonIsBoolFn isString = nullptr;
    JsonAsCStringFn asCString = nullptr;
    JsonAsStringFn asString = nullptr;
    PropBagGetStringFn propBagGetString = nullptr;
    JsonIsBoolFn isInt = nullptr;
    JsonIsBoolFn isUInt = nullptr;
    JsonAsIntFn asInt = nullptr;
    bool resolved = false;
};

struct CapturedSlot {
    ih::UiRect rect{};
    ih::CollectionKind collection = ih::CollectionKind::Unknown;
    int collectionIndex = -1;
    std::uintptr_t itemPtr = 0;
    std::uint8_t count = 0;
};

struct ContextFrameBuffer {
    void* context = nullptr;
    void* client = nullptr;
    ih::UiRect hotbarBounds{};
    bool hasHotbarBounds = false;
    bool hasContainerCollection = false;
    float hoverCursorX = 0.0f;
    float hoverCursorY = 0.0f;
    bool hasHoverCursor = false;
    std::array<CapturedSlot, kMaxCapturedSlotsPerContext> slots{};
    std::size_t slotCount = 0;
};

struct SharedRenderState {
    std::array<bool, ih::TotalInventorySlots> marked{};
    std::array<std::uint32_t, ih::TotalInventorySlots> itemRgb{};
    std::array<ih::SlotSnapshot, ih::TotalInventorySlots> inventory{};
    bool hasValidInventory = false;
};

std::atomic<ItemHighlighterModule*> g_module{nullptr};
CustomRendererRenderFn g_inventoryItemRenderOrig = nullptr;
CustomRendererRenderFn g_hotBarSlotsRenderOrig = nullptr;
UiRenderContextFinishFn g_uiFinishOrig = nullptr;
RenderHoverBoxFn g_renderHoverBoxOrig = nullptr;
HandleSelectSlotFn g_handleSelectSlotOrig = nullptr;
HandleAutoPlaceFn g_handleAutoPlaceOrig = nullptr;
GetSelectedSlotInfoFn g_getSelectedSlotInfoOrig = nullptr;

bedrocktools::hooks::Handle g_inventoryItemRenderHook = nullptr;
bedrocktools::hooks::Handle g_hotBarSlotsRenderHook = nullptr;
bedrocktools::hooks::Handle g_uiFinishHook = nullptr;
bedrocktools::hooks::Handle g_hoverBoxHook = nullptr;
bedrocktools::hooks::Handle g_handleSelectSlotHook = nullptr;
bedrocktools::hooks::Handle g_handleAutoPlaceHook = nullptr;
bedrocktools::hooks::Handle g_getSelectedSlotInfoHook = nullptr;

NbtTreeFindFn g_nbtTreeFind = nullptr;
ItemStackBaseGetRawNameIdFn g_getRawNameId = nullptr;
JsonApi g_jsonApi{};

std::mutex g_trackerMutex;
ih::InventoryMarkTracker g_tracker{};
ih::ContainerActivityState g_containerActivity{};
void* g_trackedPlayer = nullptr;
void* g_trackedLevel = nullptr;
std::vector<void*> g_activeContainers;
SharedRenderState g_sharedState{};

std::mutex g_frameMutex;
std::array<ContextFrameBuffer, kMaxTrackedContexts> g_frameBuffers{};
std::size_t g_frameBufferCount = 0;
float g_lastHoverCursorX = 0.0f;
float g_lastHoverCursorY = 0.0f;
std::uint64_t g_lastHoverTimeMs = 0;

thread_local bool g_inFinish = false;
thread_local bool g_pollingSelectedSlot = false;
std::uint64_t (*g_clockOverrideMs)() = nullptr;

std::uintptr_t untagAddress(const void* ptr) noexcept {
    return reinterpret_cast<std::uintptr_t>(ptr) & kTbiAddressMask;
}

bool isValidPtr(const void* ptr) noexcept {
    return untagAddress(ptr) >= 0x10000ULL;
}

template <class T>
bool readValue(const void* address, T& out) noexcept {
    if (!isValidPtr(address)) return false;
    std::memcpy(&out, address, sizeof(T));
    return true;
}

template <class T>
bool readField(const void* object, std::size_t offset, T& out) noexcept {
    if (!isValidPtr(object)) return false;
    std::memcpy(&out, static_cast<const std::byte*>(object) + offset, sizeof(T));
    return true;
}

void** getVtable(const void* object) noexcept {
    void** vtable = nullptr;
    if (!readField(object, 0, vtable) || !isValidPtr(vtable)) return nullptr;
    return vtable;
}

std::uint64_t steadyNowMs() noexcept {
    if (g_clockOverrideMs) return g_clockOverrideMs();
    using namespace std::chrono;
    return static_cast<std::uint64_t>(
        duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count());
}

std::uintptr_t decodeArm64BlTarget(std::uintptr_t insnAddress) noexcept {
    std::uint32_t word = 0;
    if (!readValue(reinterpret_cast<const void*>(insnAddress), word)) return 0;
    // ARM64 BL opcode: bits [31:26] == 0b100101 (0x94000000)
    if ((word & 0xFC000000u) != 0x94000000u) return 0;
    std::int32_t imm26 = static_cast<std::int32_t>(word & 0x03FFFFFFu);
    if (imm26 & 0x02000000) imm26 -= 0x04000000;
    return static_cast<std::uintptr_t>(
        static_cast<std::int64_t>(insnAddress) + static_cast<std::int64_t>(imm26) * 4LL);
}

void resolveJsonApi() {
    if (g_jsonApi.resolved) return;
    g_jsonApi.resolved = true;

    // Try dynamic symbols first (libminecraftpe.so links Json::Value via PLT/dynsym).
    auto lib = bedrocktools::hooks::openLibrary(kMinecraftLibrary);
    if (lib) {
        auto sym = [&](const char* name) -> std::uintptr_t {
            return bedrocktools::hooks::symbol(lib, name);
        };
        g_jsonApi.isNull = reinterpret_cast<JsonIsBoolFn>(sym("_ZNK4Json5Value6isNullEv"));
        g_jsonApi.isObject = reinterpret_cast<JsonIsBoolFn>(sym("_ZNK4Json5Value8isObjectEv"));
        g_jsonApi.member = reinterpret_cast<JsonMemberFn>(sym("_ZNK4Json5ValueixEPKc"));
        g_jsonApi.isString = reinterpret_cast<JsonIsBoolFn>(sym("_ZNK4Json5Value8isStringEv"));
        g_jsonApi.asCString = reinterpret_cast<JsonAsCStringFn>(sym("_ZNK4Json5Value9asCStringEv"));
        g_jsonApi.asString = reinterpret_cast<JsonAsStringFn>(
            sym("_ZNK4Json5Value8asStringERKNSt6__ndk112basic_stringIcNS1_11char_traitsIcEENS1_9allocatorIcEEEE"));
        g_jsonApi.isInt = reinterpret_cast<JsonIsBoolFn>(sym("_ZNK4Json5Value5isIntEv"));
        g_jsonApi.isUInt = reinterpret_cast<JsonIsBoolFn>(sym("_ZNK4Json5Value6isUIntEv"));
        g_jsonApi.asInt = reinterpret_cast<JsonAsIntFn>(sym("_ZNK4Json5Value5asIntEi"));
        bedrocktools::hooks::closeLibrary(lib);
    }

    // Fallback: decode the exact ARM64 BL instructions inside InventoryItemRenderer::_render.
    const std::uintptr_t renderInternal = bedrocktools::memory::resolve(
        bedrocktools::memory::SignatureId::InventoryItemRendererRenderInternal);
    if (!renderInternal) return;

    if (!g_jsonApi.isNull) {
        g_jsonApi.isNull = reinterpret_cast<JsonIsBoolFn>(
            decodeArm64BlTarget(renderInternal + kRenderInternalBlJsonIsNull));
    }
    if (!g_jsonApi.isObject) {
        g_jsonApi.isObject = reinterpret_cast<JsonIsBoolFn>(
            decodeArm64BlTarget(renderInternal + kRenderInternalBlJsonIsObject));
    }
    if (!g_jsonApi.member) {
        g_jsonApi.member = reinterpret_cast<JsonMemberFn>(
            decodeArm64BlTarget(renderInternal + kRenderInternalBlJsonMember));
    }
    if (!g_jsonApi.isInt) {
        g_jsonApi.isInt = reinterpret_cast<JsonIsBoolFn>(
            decodeArm64BlTarget(renderInternal + kRenderInternalBlJsonIsInt));
    }
    if (!g_jsonApi.isUInt) {
        g_jsonApi.isUInt = reinterpret_cast<JsonIsBoolFn>(
            decodeArm64BlTarget(renderInternal + kRenderInternalBlJsonIsUInt));
    }
    if (!g_jsonApi.asInt) {
        g_jsonApi.asInt = reinterpret_cast<JsonAsIntFn>(
            decodeArm64BlTarget(renderInternal + kRenderInternalBlJsonAsInt));
    }

    const std::uintptr_t propBagGetStr = decodeArm64BlTarget(
        renderInternal + kRenderInternalBlPropBagGetString);
    if (propBagGetStr) {
        g_jsonApi.propBagGetString = reinterpret_cast<PropBagGetStringFn>(propBagGetStr);
        if (!g_jsonApi.isString) {
            g_jsonApi.isString = reinterpret_cast<JsonIsBoolFn>(
                decodeArm64BlTarget(propBagGetStr + kPropBagGetStringBlJsonIsString));
        }
        if (!g_jsonApi.asString) {
            g_jsonApi.asString = reinterpret_cast<JsonAsStringFn>(
                decodeArm64BlTarget(propBagGetStr + kPropBagGetStringBlJsonAsString));
        }
    }
}

void readControlCollectionBinding(
    void* uiControl,
    ih::CollectionKind& outCollection,
    int& outIndex,
    bool& outIsContainerCollection,
    bool readIndex) {
    outCollection = ih::CollectionKind::Unknown;
    outIndex = -1;
    outIsContainerCollection = false;
    if (!isValidPtr(uiControl)) return;

    void* propBagComp = nullptr;
    if (!readField(uiControl, offsets::UIControl::mPropertyBag, propBagComp) || !isValidPtr(propBagComp)) {
        return;
    }
    const void* jsonRoot = static_cast<const std::byte*>(propBagComp) + offsets::UIControl::PropertyBagJsonOffset;
    if (!g_jsonApi.isNull || !g_jsonApi.isObject || !g_jsonApi.member) return;
    if (g_jsonApi.isNull(jsonRoot) || !g_jsonApi.isObject(jsonRoot)) return;

    auto classifyName = [&](std::string_view name) {
        outCollection = ih::classifyCollection(name);
        outIsContainerCollection = ih::isContainerOnlyCollection(name);
    };

    // Read "#collection_name"
    const void* nameVal = g_jsonApi.member(jsonRoot, "#collection_name");
    if (isValidPtr(nameVal) && g_jsonApi.isString && g_jsonApi.isString(nameVal)) {
        if (g_jsonApi.asCString) {
            const char* cstr = g_jsonApi.asCString(nameVal);
            if (cstr) classifyName(cstr);
        } else if (g_jsonApi.asString) {
            static const std::string kEmpty;
            const std::string name = g_jsonApi.asString(nameVal, kEmpty);
            classifyName(name);
        }
    } else if (g_jsonApi.propBagGetString) {
        static const std::string kEmpty;
        const std::string name = g_jsonApi.propBagGetString(jsonRoot, "#collection_name", 16, kEmpty);
        classifyName(name);
    }

    // Read "#collection_index" only when slot rendering needs it.
    if (readIndex && g_jsonApi.isInt && g_jsonApi.isUInt && g_jsonApi.asInt) {
        const void* idxVal = g_jsonApi.member(jsonRoot, "#collection_index");
        if (isValidPtr(idxVal) && (g_jsonApi.isInt(idxVal) || g_jsonApi.isUInt(idxVal))) {
            outIndex = g_jsonApi.asInt(idxVal, -1);
        }
    }
}

void* stackItemPtr(const void* stack) noexcept {
    void* counter = nullptr;
    if (!readField(stack, offsets::Inventory::ItemStackItemCounter, counter) || !isValidPtr(counter)) {
        return nullptr;
    }
    void* item = nullptr;
    if (!readField(counter, 0, item) || !isValidPtr(item)) return nullptr;
    return item;
}

void* nbtFindNode(void* compound, const char* key, std::size_t keyLen) {
    if (!isValidPtr(compound) || !g_nbtTreeFind) return nullptr;
    auto* base = static_cast<std::byte*>(compound);
    const NbtTreeKey searchKey{key, keyLen};
    void* node = g_nbtTreeFind(base + offsets::ShulkerPreview::CompoundTagTreeRoot, &searchKey);
    if (!isValidPtr(node) || node == base + offsets::ShulkerPreview::CompoundTagTreeEnd) {
        return nullptr;
    }
    return node;
}

template <std::size_t N>
bool nbtContains(void* compound, const char (&key)[N]) {
    return nbtFindNode(compound, key, N - 1) != nullptr;
}

bool stackHasEnchantment(void* stack) {
    void* userData = nullptr;
    if (!readField(stack, offsets::ShulkerPreview::ItemStackBaseUserData, userData) || !isValidPtr(userData)) {
        return false;
    }
    return nbtContains(userData, "ench") ||
           nbtContains(userData, "Enchantments") ||
           nbtContains(userData, "StoredEnchantments") ||
           nbtContains(userData, "minecraft:enchantments") ||
           nbtContains(userData, "minecraft:stored_enchantments");
}

std::string stackCustomDisplayName(void* stack) {
#ifdef __ANDROID__
    void* userData = nullptr;
    if (!readField(stack, offsets::ShulkerPreview::ItemStackBaseUserData, userData) || !isValidPtr(userData)) {
        return {};
    }
    void* displayNode = nbtFindNode(userData, "display", 7);
    if (!displayNode) return {};
    std::uint32_t displayType = 0;
    if (!readField(displayNode, offsets::ShulkerPreview::NbtNodeType, displayType) || displayType != 10) {
        return {};
    }
    void* displayCompound = static_cast<std::byte*>(displayNode) + offsets::ShulkerPreview::NbtNodePayload;
    void* nameNode = nbtFindNode(displayCompound, "Name", 4);
    if (!nameNode) return {};
    std::uint32_t nameType = 0;
    if (!readField(nameNode, offsets::ShulkerPreview::NbtNodeType, nameType) || nameType != 8) {
        return {};
    }
    // StringTag payload starts at NbtNodePayload (+0x38) with an 8-byte vtable
    // followed by std::string at +0x40 (NbtNodeNumericValue).
    const auto* strPtr = reinterpret_cast<const std::string*>(
        static_cast<const std::byte*>(nameNode) + offsets::ShulkerPreview::NbtNodeNumericValue);
    if (!isValidPtr(strPtr)) return {};
    if (strPtr->size() <= 256) return *strPtr;
    return {};
#else
    (void)stack;
    return {};
#endif
}

std::uint32_t computeStackNameColorRgb(void* stack) {
    if (!isValidPtr(stack)) return 0xFFFFFFu;
    std::string rawName;
    if (g_getRawNameId) {
        rawName = g_getRawNameId(stack);
    }
    const bool enchanted = stackHasEnchantment(stack);
    const std::string customName = stackCustomDisplayName(stack);
    return ih::itemNameColorRgb(rawName, enchanted, customName);
}

bool readPlayerInventory(
    void* player,
    std::array<ih::SlotSnapshot, ih::TotalInventorySlots>& outSlots,
    std::array<void*, ih::TotalInventorySlots>& outStackPtrs,
    int& outSelectedSlot) {
    outSlots.fill({});
    outStackPtrs.fill(nullptr);
    outSelectedSlot = -1;

    if (!isValidPtr(player)) return false;
    void* proxy = nullptr;
    if (!readField(player, offsets::Inventory::PlayerInventory, proxy) || !isValidPtr(proxy)) {
        return false;
    }

    int selected = -1;
    if (readField(proxy, offsets::Inventory::PlayerInventorySelectedSlot, selected) &&
        selected >= 0 && selected < static_cast<int>(ih::HotbarSlotCount)) {
        outSelectedSlot = selected;
    }

    void* container = nullptr;
    if (!readField(proxy, offsets::Inventory::PlayerInventoryContainer, container) || !isValidPtr(container)) {
        return false;
    }

    std::uintptr_t begin = 0;
    std::uintptr_t end = 0;
    if (!readField(container, offsets::Inventory::FillingContainerItems, begin) ||
        !readField(container, offsets::Inventory::FillingContainerItems + sizeof(void*), end)) {
        return false;
    }
    if (!isValidPtr(reinterpret_cast<const void*>(begin)) || end < begin || (begin % alignof(void*)) != 0) {
        return false;
    }
    const std::uintptr_t span = end - begin;
    if ((span % offsets::Inventory::ItemStackSize) != 0) return false;
    const std::size_t count = static_cast<std::size_t>(span / offsets::Inventory::ItemStackSize);
    if (count == 0 || count > kMaxContainerSlots) return false;

    const std::size_t slotsToRead = std::min(count, ih::TotalInventorySlots);
    for (std::size_t i = 0; i < slotsToRead; ++i) {
        void* stack = reinterpret_cast<void*>(begin + i * offsets::Inventory::ItemStackSize);
        std::uint8_t validByte = 0;
        std::uint8_t stackCount = 0;
        if (!readField(stack, offsets::Inventory::ItemStackValid, validByte) ||
            !readField(stack, offsets::Inventory::ItemStackCount, stackCount)) {
            continue;
        }
        void* item = (validByte != 0 && stackCount > 0) ? stackItemPtr(stack) : nullptr;
        if (item) {
            outSlots[i].itemPtr = reinterpret_cast<std::uintptr_t>(item);
            outSlots[i].count = stackCount;
            outSlots[i].valid = true;
            outStackPtrs[i] = stack;
        }
    }
    return true;
}

ContextFrameBuffer* findOrCreateFrameBufferLocked(void* context) {
    for (std::size_t i = 0; i < g_frameBufferCount; ++i) {
        if (g_frameBuffers[i].context == context) return &g_frameBuffers[i];
    }
    if (g_frameBufferCount < kMaxTrackedContexts) {
        auto& buf = g_frameBuffers[g_frameBufferCount++];
        buf = ContextFrameBuffer{};
        buf.context = context;
        return &buf;
    }
    // Evict oldest slot to guarantee bounded memory even if a screen skipped finish().
    for (std::size_t i = 1; i < kMaxTrackedContexts; ++i) {
        g_frameBuffers[i - 1] = g_frameBuffers[i];
    }
    auto& buf = g_frameBuffers[kMaxTrackedContexts - 1];
    buf = ContextFrameBuffer{};
    buf.context = context;
    return &buf;
}

bool popFrameBuffer(void* context, ContextFrameBuffer& out) {
    std::lock_guard lock(g_frameMutex);
    for (std::size_t i = 0; i < g_frameBufferCount; ++i) {
        if (g_frameBuffers[i].context != context) continue;
        out = g_frameBuffers[i];
        for (std::size_t j = i + 1; j < g_frameBufferCount; ++j) {
            g_frameBuffers[j - 1] = g_frameBuffers[j];
        }
        g_frameBuffers[--g_frameBufferCount] = ContextFrameBuffer{};
        return true;
    }
    return false;
}

void clearAllFrameBuffers() {
    std::lock_guard lock(g_frameMutex);
    for (auto& buf : g_frameBuffers) buf = ContextFrameBuffer{};
    g_frameBufferCount = 0;
    g_lastHoverTimeMs = 0;
}

RectangleArea getFullClippingRectangle(void* context) {
    RectangleArea result{};
    void** vtable = getVtable(context);
    if (!vtable || !isValidPtr(vtable[offsets::VTable::MinecraftUIRenderContextGetFullClippingRectangle])) {
        return result;
    }
    using Fn = RectangleArea (*)(void*);
    return reinterpret_cast<Fn>(vtable[offsets::VTable::MinecraftUIRenderContextGetFullClippingRectangle])(context);
}

bool validClipRect(const RectangleArea& area) noexcept {
    return std::isfinite(area.x0) && std::isfinite(area.x1) &&
           std::isfinite(area.y0) && std::isfinite(area.y1) &&
           area.x1 > area.x0 && area.y1 > area.y0;
}

void drawFilledRect(void* context, const RectangleArea& area, float r, float g, float b, float alpha) {
    void** vtable = getVtable(context);
    if (!vtable || !isValidPtr(vtable[offsets::VTable::MinecraftUIRenderContextFillRectangle])) return;
    using FillRectFn = void (*)(void*, const RectangleArea&, const UiColor&, float);
    const UiColor color{r, g, b, 1.0f};
    reinterpret_cast<FillRectFn>(vtable[offsets::VTable::MinecraftUIRenderContextFillRectangle])(
        context, area, color, alpha);
}

void flushUiImages(void* context) {
    void** vtable = getVtable(context);
    if (!vtable || !isValidPtr(vtable[offsets::VTable::MinecraftUIRenderContextFlushImages])) return;
    using FlushFn = void (*)(void*, const UiColor&, float, const FlushHashedString&);
    static const FlushHashedString kMaterial("ui_flush");
    static constexpr UiColor kWhite{1.0f, 1.0f, 1.0f, 1.0f};
    reinterpret_cast<FlushFn>(vtable[offsets::VTable::MinecraftUIRenderContextFlushImages])(
        context, kWhite, 1.0f, kMaterial);
}

void pollContainerSelectedSlotHover(const ih::Config& cfg) {
    if (!cfg.clearOnHover) return;
    void* controller = nullptr;
    {
        std::lock_guard lock(g_trackerMutex);
        if (g_activeContainers.empty()) return;
        controller = g_activeContainers.back();
    }
    if (!isValidPtr(controller)) return;
    void** vtable = getVtable(controller);
    constexpr std::size_t kSlot = offsets::VTable::ContainerScreenControllerGetSelectedSlotInfo;
    if (!vtable || !isValidPtr(vtable[kSlot])) return;

    struct PollScope {
        bool prev;
        PollScope() : prev(g_pollingSelectedSlot) { g_pollingSelectedSlot = true; }
        ~PollScope() { g_pollingSelectedSlot = prev; }
    } scope;

    const SelectedSlotInfo info = reinterpret_cast<GetSelectedSlotInfoFn>(vtable[kSlot])(controller);
    if (!isValidPtr(info.slot)) return;
    if (info.slot->index < 0 || info.slot->collection.empty()) return;

    auto* mod = g_module.load(std::memory_order_acquire);
    bool anyLeft = false;
    {
        std::lock_guard lock(g_trackerMutex);
        g_tracker.onSlotHovered(info.slot->collection, info.slot->index, cfg);
        g_sharedState.marked = g_tracker.markedSnapshot();
        anyLeft = g_tracker.anyMarked();
    }
    if (mod) mod->setHasMarked(anyLeft);
}

void inventoryItemRendererDetour(void* self, void* uiContext, void* client, void* owner, int pass) {
    if (g_inventoryItemRenderOrig) {
        g_inventoryItemRenderOrig(self, uiContext, client, owner, pass);
    }

    auto* mod = g_module.load(std::memory_order_acquire);
    if (!mod || !mod->enabled) return;
    if (!isValidPtr(self) || !isValidPtr(uiContext) || !isValidPtr(owner)) return;

    const bool hasMarked = mod->hasMarkedSlots();
    bool needContainerProbe = false;
    {
        std::lock_guard lock(g_frameMutex);
        ContextFrameBuffer* buf = findOrCreateFrameBufferLocked(uiContext);
        if (!buf) return;
        if (!buf->client) buf->client = client;
        // Probe #collection_name on the first non-HUD slot even when no items
        // are marked (and even on empty slots) so opening Inventory/Chests
        // immediately suppresses false marks during manual item moves.
        needContainerProbe = !buf->hasContainerCollection && !buf->hasHotbarBounds;
    }

    ih::CollectionKind collection = ih::CollectionKind::Unknown;
    int collectionIndex = -1;
    bool isContainerCollection = false;
    bool bindingRead = false;

    if (needContainerProbe) {
        readControlCollectionBinding(owner, collection, collectionIndex, isContainerCollection, hasMarked);
        bindingRead = true;
        if (isContainerCollection) {
            std::lock_guard lock(g_frameMutex);
            ContextFrameBuffer* buf = findOrCreateFrameBufferLocked(uiContext);
            if (buf) buf->hasContainerCollection = true;
        }
    }

    if (!hasMarked) return;

    // Skip hidden controls or empty item renderers (mirrors 0x9A26830..0x9A26844).
    std::uint8_t hidden = 0;
    if (readField(self, offsets::InventoryItemRenderer::mHidden, hidden) && hidden != 0) return;
    void* itemCounter = nullptr;
    if (!readField(self, offsets::InventoryItemRenderer::mItemCounter, itemCounter) || !isValidPtr(itemCounter)) {
        return;
    }
    void* itemPtr = nullptr;
    if (!readField(itemCounter, 0, itemPtr) || !isValidPtr(itemPtr)) return;

    float pos[2]{0.0f, 0.0f};
    float size[2]{0.0f, 0.0f};
    if (!readField(owner, offsets::UIControl::mPosition, pos) ||
        !readField(owner, offsets::UIControl::mSize, size)) {
        return;
    }
    const ih::UiRect rect{pos[0], pos[1], size[0], size[1]};
    if (!rect.valid()) return;

    if (!bindingRead) {
        readControlCollectionBinding(owner, collection, collectionIndex, isContainerCollection, true);
    }

    std::uint8_t stackCount = 0;
    readField(self, offsets::InventoryItemRenderer::mItemStack + offsets::Inventory::ItemStackCount, stackCount);

    std::lock_guard lock(g_frameMutex);
    ContextFrameBuffer* buf = findOrCreateFrameBufferLocked(uiContext);
    if (!buf) return;
    if (!buf->client) buf->client = client;
    if (isContainerCollection) buf->hasContainerCollection = true;

    // Avoid duplicating the same slot rect across multi-pass UI rendering.
    for (std::size_t i = 0; i < buf->slotCount; ++i) {
        const auto& prev = buf->slots[i].rect;
        if (std::fabs(prev.x - rect.x) < 0.5f && std::fabs(prev.y - rect.y) < 0.5f) {
            if (buf->slots[i].collectionIndex < 0 && collectionIndex >= 0) {
                buf->slots[i].collection = collection;
                buf->slots[i].collectionIndex = collectionIndex;
            }
            return;
        }
    }
    if (buf->slotCount < kMaxCapturedSlotsPerContext) {
        buf->slots[buf->slotCount++] = CapturedSlot{
            rect,
            collection,
            collectionIndex,
            reinterpret_cast<std::uintptr_t>(itemPtr),
            stackCount,
        };
    }
}

void hotBarSlotsRendererDetour(void* self, void* uiContext, void* client, void* owner, int pass) {
    if (g_hotBarSlotsRenderOrig) {
        g_hotBarSlotsRenderOrig(self, uiContext, client, owner, pass);
    }

    auto* mod = g_module.load(std::memory_order_acquire);
    if (!mod || !mod->enabled) return;
    if (!isValidPtr(uiContext) || !isValidPtr(owner)) return;

    float pos[2]{0.0f, 0.0f};
    float size[2]{0.0f, 0.0f};
    if (!readField(owner, offsets::UIControl::mPosition, pos) ||
        !readField(owner, offsets::UIControl::mSize, size)) {
        return;
    }
    const ih::UiRect rect{pos[0], pos[1], size[0], size[1]};
    if (!rect.valid() || rect.w < 36.0f) return;

    std::lock_guard lock(g_frameMutex);
    ContextFrameBuffer* buf = findOrCreateFrameBufferLocked(uiContext);
    if (!buf) return;
    if (!buf->client) buf->client = client;
    buf->hotbarBounds = rect;
    buf->hasHotbarBounds = true;
}

void renderHoverBoxDetour(void* self, void* uiContext, void* client, void* area, float value) {
    if (g_renderHoverBoxOrig) {
        g_renderHoverBoxOrig(self, uiContext, client, area, value);
    }

    auto* mod = g_module.load(std::memory_order_acquire);
    if (!mod || !mod->enabled || !mod->hasMarkedSlots()) return;
    if (!isValidPtr(self) || !isValidPtr(uiContext)) return;

    float cursorX = 0.0f;
    float cursorY = 0.0f;
    if (!readField(self, offsets::ShulkerPreview::HoverRendererCursorX, cursorX) ||
        !readField(self, offsets::ShulkerPreview::HoverRendererCursorY, cursorY)) {
        return;
    }
    if (!std::isfinite(cursorX) || !std::isfinite(cursorY)) return;

    std::lock_guard lock(g_frameMutex);
    g_lastHoverCursorX = cursorX;
    g_lastHoverCursorY = cursorY;
    g_lastHoverTimeMs = steadyNowMs();
    ContextFrameBuffer* buf = findOrCreateFrameBufferLocked(uiContext);
    if (!buf) return;
    buf->hoverCursorX = cursorX;
    buf->hoverCursorY = cursorY;
    buf->hasHoverCursor = true;
}

void handleSelectSlotDetour(void* controller, const std::string& collection, int index) {
    // Record container activity BEFORE calling original so concurrent ticks
    // never see the moved item before inContainer suppression is active.
    auto* mod = g_module.load(std::memory_order_acquire);
    if (mod && mod->enabled) {
        mod->onSlotSelected(collection, index, controller);
    }
    if (g_handleSelectSlotOrig) {
        g_handleSelectSlotOrig(controller, collection, index);
    }
}

void handleAutoPlaceDetour(void* controller, int amount, const std::string& collection, int index) {
    auto* mod = g_module.load(std::memory_order_acquire);
    if (mod && mod->enabled) {
        mod->onSlotSelected(collection, index, controller);
    }
    if (g_handleAutoPlaceOrig) {
        g_handleAutoPlaceOrig(controller, amount, collection, index);
    }
}

SelectedSlotInfo getSelectedSlotInfoDetour(const void* controller) {
    const SelectedSlotInfo info = g_getSelectedSlotInfoOrig
        ? g_getSelectedSlotInfoOrig(controller)
        : SelectedSlotInfo{nullptr, -1};
    if (!g_pollingSelectedSlot) {
        auto* mod = g_module.load(std::memory_order_acquire);
        if (mod && mod->enabled && isValidPtr(controller)) {
            mod->observeContainerController(const_cast<void*>(controller));
            if (isValidPtr(info.slot) && info.slot->index >= 0 && !info.slot->collection.empty()) {
                const ih::Config cfg = mod->snapshotConfig();
                if (cfg.clearOnHover && mod->hasMarkedSlots()) {
                    bool anyLeft = false;
                    {
                        std::lock_guard lock(g_trackerMutex);
                        g_tracker.onSlotHovered(info.slot->collection, info.slot->index, cfg);
                        g_sharedState.marked = g_tracker.markedSnapshot();
                        anyLeft = g_tracker.anyMarked();
                    }
                    mod->setHasMarked(anyLeft);
                }
            }
        }
    }
    return info;
}

void renderStarsForContext(void* uiContext, const ContextFrameBuffer& frame) {
    auto* mod = g_module.load(std::memory_order_acquire);
    if (!mod || !mod->enabled || !mod->hasMarkedSlots()) return;

    // Verify this UIRenderContext belongs to the active ClientInstance.
    void* activeClient = bedrocktools::core::gamehooks::clientInstance();
    void* ctxClient = frame.client;
    if (!isValidPtr(ctxClient)) {
        readField(uiContext, offsets::MinecraftUIRenderContext::mClient, ctxClient);
    }
    if (!isValidPtr(ctxClient) || (isValidPtr(activeClient) && ctxClient != activeClient)) {
        return;
    }

    const ih::Config cfg = mod->snapshotConfig();
    const bool inContainer = mod->isContainerOpen();

    if (inContainer && cfg.clearOnHover) {
        pollContainerSelectedSlotHover(cfg);
    }

    SharedRenderState state{};
    {
        std::lock_guard lock(g_trackerMutex);
        state = g_sharedState;
    }
    if (!state.hasValidInventory) return;

    // Map each captured UI slot to a canonical player inventory slot (0..35).
    std::array<ih::UiRect, ih::TotalInventorySlots> slotRects{};
    std::array<bool, ih::TotalInventorySlots> slotHasRect{};
    std::array<bool, ih::TotalInventorySlots> slotFromHudHotbar{};

    std::vector<ih::UnresolvedSlotCandidate> unresolved;
    unresolved.reserve(frame.slotCount);

    for (std::size_t i = 0; i < frame.slotCount; ++i) {
        const auto& cap = frame.slots[i];
        int playerSlot = -1;
        bool fromHudHotbar = false;

        // Tier 1: exact PropertyBag (#collection_name + #collection_index).
        if (cap.collection != ih::CollectionKind::Unknown && cap.collectionIndex >= 0) {
            if (cap.collection == ih::CollectionKind::Hotbar && cap.collectionIndex < static_cast<int>(ih::HotbarSlotCount)) {
                playerSlot = cap.collectionIndex;
                fromHudHotbar = frame.hasHotbarBounds &&
                    ih::resolveHotbarSlotFromBounds(frame.hotbarBounds, cap.rect) >= 0;
            } else if (cap.collection == ih::CollectionKind::Inventory &&
                       cap.collectionIndex < static_cast<int>(ih::MainInventorySlotCount)) {
                playerSlot = static_cast<int>(ih::HotbarSlotCount) + cap.collectionIndex;
            } else if (cap.collection == ih::CollectionKind::Combined &&
                       cap.collectionIndex < static_cast<int>(ih::TotalInventorySlots)) {
                playerSlot = cap.collectionIndex;
            }
        }

        // Tier 2: HUD hotbar bounds projection from HotBarSlotsRenderer.
        if (playerSlot < 0 && frame.hasHotbarBounds) {
            const int hotbarSlot = ih::resolveHotbarSlotFromBounds(frame.hotbarBounds, cap.rect);
            if (hotbarSlot >= 0) {
                playerSlot = hotbarSlot;
                fromHudHotbar = true;
            }
        }

        if (playerSlot >= 0 && playerSlot < static_cast<int>(ih::TotalInventorySlots)) {
            const auto idx = static_cast<std::size_t>(playerSlot);
            if (!slotHasRect[idx]) {
                slotRects[idx] = cap.rect;
                slotHasRect[idx] = true;
                slotFromHudHotbar[idx] = fromHudHotbar;
            }
        } else if (cap.collection != ih::CollectionKind::Unknown) {
            unresolved.push_back(ih::UnresolvedSlotCandidate{
                cap.rect,
                cap.collection,
                cap.itemPtr,
                cap.count,
                -1,
            });
        }
    }

    // Tier 3: container fallback when #collection_index wasn't on the child control.
    if (!unresolved.empty()) {
        ih::resolveCollectionFallbackSlots(unresolved, state.inventory);
        for (const auto& c : unresolved) {
            if (c.resolvedSlot >= 0 && c.resolvedSlot < static_cast<int>(ih::TotalInventorySlots)) {
                const auto idx = static_cast<std::size_t>(c.resolvedSlot);
                if (!slotHasRect[idx]) {
                    slotRects[idx] = c.rect;
                    slotHasRect[idx] = true;
                    slotFromHudHotbar[idx] = false;
                }
            }
        }
    }

    // Direct HotBarSlotsRenderer fallback for HUD hotbar slots (0..8) in case
    // HUD hotbar icons were drawn directly without InventoryItemRenderer.
    if (frame.hasHotbarBounds) {
        for (std::size_t slot = 0; slot < ih::HotbarSlotCount; ++slot) {
            if (slotHasRect[slot] || !state.marked[slot] || !state.inventory[slot].valid) continue;
            const ih::UiRect fallbackRect = ih::hotbarSlotIconRect(frame.hotbarBounds, static_cast<int>(slot));
            if (fallbackRect.valid()) {
                slotRects[slot] = fallbackRect;
                slotHasRect[slot] = true;
                slotFromHudHotbar[slot] = true;
            }
        }
    }

    // Clear hovered slot via HoverTextRenderer cursor hit-test (mouse/controller).
    bool hasHoverCursor = frame.hasHoverCursor;
    float hoverX = frame.hoverCursorX;
    float hoverY = frame.hoverCursorY;
    const std::uint64_t nowMs = steadyNowMs();
    if (!hasHoverCursor && inContainer && cfg.clearOnHover) {
        std::lock_guard lock(g_frameMutex);
        if (g_lastHoverTimeMs != 0 && nowMs >= g_lastHoverTimeMs && (nowMs - g_lastHoverTimeMs) <= 100ULL) {
            hasHoverCursor = true;
            hoverX = g_lastHoverCursorX;
            hoverY = g_lastHoverCursorY;
        }
    }
    if (inContainer && cfg.clearOnHover && hasHoverCursor) {
        bool clearedAny = false;
        for (std::size_t slot = 0; slot < ih::TotalInventorySlots; ++slot) {
            if (!slotHasRect[slot] || !state.marked[slot]) continue;
            if (slotRects[slot].contains(hoverX, hoverY)) {
                state.marked[slot] = false;
                clearedAny = true;
                std::lock_guard lock(g_trackerMutex);
                g_tracker.clearSlot(static_cast<int>(slot));
                g_sharedState.marked[slot] = false;
            }
        }
        if (clearedAny) {
            bool anyLeft = false;
            for (bool m : state.marked) anyLeft = anyLeft || m;
            mod->setHasMarked(anyLeft);
        }
    }

    const RectangleArea clip = getFullClippingRectangle(uiContext);
    const bool hasClip = validClipRect(clip);

    void* screenContext = nullptr;
    readField(uiContext, offsets::ShulkerPreview::MinecraftUIRenderContextScreenContext, screenContext);
    ScopedShaderColor shaderColor(screenContext);
    if (!shaderColor) return;

    bool drewAny = false;

    for (std::size_t slot = 0; slot < ih::TotalInventorySlots; ++slot) {
        if (!slotHasRect[slot] || !state.marked[slot] || !state.inventory[slot].valid) continue;
        // Respect showOnHotbar for the HUD hotbar; inside an open container or
        // inventory screen, all 36 player slots remain highlighted.
        if (slotFromHudHotbar[slot] && !cfg.showOnHotbar) continue;

        const ih::UiRect& rect = slotRects[slot];
        if (hasClip) {
            if (rect.x + rect.w <= clip.x0 || rect.x >= clip.x1 ||
                rect.y + rect.h <= clip.y0 || rect.y >= clip.y1) {
                continue;
            }
        }

        const auto starRects = ih::buildStarRects(
            rect.x,
            rect.y,
            rect.w,
            rect.h,
            cfg.iconPosition,
            nowMs,
            cfg.useItemNameColor,
            state.itemRgb[slot]);

        for (const auto& sr : starRects) {
            RectangleArea area{sr.x0, sr.x1, sr.y0, sr.y1};
            if (hasClip) {
                area.x0 = std::max(area.x0, clip.x0);
                area.y0 = std::max(area.y0, clip.y0);
                area.x1 = std::min(area.x1, clip.x1);
                area.y1 = std::min(area.y1, clip.y1);
                if (area.x1 <= area.x0 || area.y1 <= area.y0) continue;
            }
            drawFilledRect(uiContext, area, sr.r, sr.g, sr.b, 1.0f);
            drewAny = true;
        }
    }

    if (drewAny) {
        flushUiImages(uiContext);
    }
}

void uiRenderContextFinishDetour(void* uiContext) {
    if (!g_inFinish && isValidPtr(uiContext)) {
        ContextFrameBuffer frame{};
        if (popFrameBuffer(uiContext, frame)) {
            auto* mod = g_module.load(std::memory_order_acquire);
            if (mod && mod->enabled) {
                const std::uint64_t nowMs = steadyNowMs();
                if (frame.hasContainerCollection) {
                    std::lock_guard lock(g_trackerMutex);
                    g_containerActivity.onContainerUiFrame(nowMs);
                } else if (frame.hasHotbarBounds) {
                    const ih::Config cfg = mod->snapshotConfig();
                    bool closed = false;
                    bool anyLeft = false;
                    {
                        std::lock_guard lock(g_trackerMutex);
                        closed = g_containerActivity.onHudOnlyFrame(nowMs);
                        if (closed) {
                            g_activeContainers.clear();
                            g_tracker.onContainerClosed(cfg);
                            g_sharedState.marked = g_tracker.markedSnapshot();
                        }
                        anyLeft = g_tracker.anyMarked();
                    }
                    if (closed) {
                        mod->setHasMarked(anyLeft);
                    }
                }
                if (mod->hasMarkedSlots()) {
                    g_inFinish = true;
                    renderStarsForContext(uiContext, frame);
                    g_inFinish = false;
                }
            }
        }
    }
    if (g_uiFinishOrig) {
        g_uiFinishOrig(uiContext);
    }
}

void installNativeHooks() {
    resolveJsonApi();

    if (!g_nbtTreeFind) {
        g_nbtTreeFind = reinterpret_cast<NbtTreeFindFn>(
            bedrocktools::memory::resolve(bedrocktools::memory::SignatureId::NbtTreeFind));
    }
    if (!g_getRawNameId) {
        g_getRawNameId = reinterpret_cast<ItemStackBaseGetRawNameIdFn>(
            bedrocktools::memory::resolve(bedrocktools::memory::SignatureId::ItemStackBaseGetRawNameId));
    }

    if (!g_inventoryItemRenderHook) {
        const std::uintptr_t target = pl::memory::resolveVtableFunction(
            "21InventoryItemRenderer",
            offsets::VTable::InventoryItemRendererRender,
            kMinecraftLibrary);
        if (target) {
            g_inventoryItemRenderHook = bedrocktools::hooks::install(
                reinterpret_cast<void*>(target),
                reinterpret_cast<void*>(inventoryItemRendererDetour),
                reinterpret_cast<void**>(&g_inventoryItemRenderOrig));
        }
    }

    if (!g_hotBarSlotsRenderHook) {
        const std::uintptr_t target = pl::memory::resolveVtableFunction(
            "19HotBarSlotsRenderer",
            offsets::VTable::HotBarSlotsRendererRender,
            kMinecraftLibrary);
        if (target) {
            g_hotBarSlotsRenderHook = bedrocktools::hooks::install(
                reinterpret_cast<void*>(target),
                reinterpret_cast<void*>(hotBarSlotsRendererDetour),
                reinterpret_cast<void**>(&g_hotBarSlotsRenderOrig));
        }
    }

    if (!g_uiFinishHook) {
        const std::uintptr_t target = pl::memory::resolveVtableFunction(
            "24MinecraftUIRenderContext",
            offsets::VTable::MinecraftUIRenderContextFinish,
            kMinecraftLibrary);
        if (target) {
            g_uiFinishHook = bedrocktools::hooks::install(
                reinterpret_cast<void*>(target),
                reinterpret_cast<void*>(uiRenderContextFinishDetour),
                reinterpret_cast<void**>(&g_uiFinishOrig));
        }
    }

    if (!g_hoverBoxHook) {
        const std::uintptr_t target = pl::memory::resolveVtableFunction(
            "17HoverTextRenderer",
            offsets::VTable::HoverTextRendererRenderHoverBox,
            kMinecraftLibrary);
        if (target) {
            g_hoverBoxHook = bedrocktools::hooks::install(
                reinterpret_cast<void*>(target),
                reinterpret_cast<void*>(renderHoverBoxDetour),
                reinterpret_cast<void**>(&g_renderHoverBoxOrig));
        }
    }

    if (!g_handleSelectSlotHook) {
        std::uintptr_t target = bedrocktools::memory::resolve(
            bedrocktools::memory::SignatureId::ContainerScreenControllerHandleSelectSlot);
        if (!target) {
            target = pl::memory::resolveVtableFunction(
                "25ContainerScreenController",
                offsets::VTable::ContainerScreenControllerHandleSelectSlot,
                kMinecraftLibrary);
        }
        if (target) {
            g_handleSelectSlotHook = bedrocktools::hooks::install(
                reinterpret_cast<void*>(target),
                reinterpret_cast<void*>(handleSelectSlotDetour),
                reinterpret_cast<void**>(&g_handleSelectSlotOrig));
        }
    }

    if (!g_handleAutoPlaceHook) {
        const std::uintptr_t target = bedrocktools::memory::resolve(
            bedrocktools::memory::SignatureId::ContainerScreenControllerHandleAutoPlace);
        if (target) {
            g_handleAutoPlaceHook = bedrocktools::hooks::install(
                reinterpret_cast<void*>(target),
                reinterpret_cast<void*>(handleAutoPlaceDetour),
                reinterpret_cast<void**>(&g_handleAutoPlaceOrig));
        }
    }

    if (!g_getSelectedSlotInfoHook) {
        std::uintptr_t target = bedrocktools::memory::resolve(
            bedrocktools::memory::SignatureId::ContainerScreenControllerGetSelectedSlotInfo);
        if (!target) {
            target = pl::memory::resolveVtableFunction(
                "25ContainerScreenController",
                offsets::VTable::ContainerScreenControllerGetSelectedSlotInfo,
                kMinecraftLibrary);
        }
        if (target) {
            g_getSelectedSlotInfoHook = bedrocktools::hooks::install(
                reinterpret_cast<void*>(target),
                reinterpret_cast<void*>(getSelectedSlotInfoDetour),
                reinterpret_cast<void**>(&g_getSelectedSlotInfoOrig));
        }
    }
}

} // namespace

ItemHighlighterModule::ItemHighlighterModule()
    : Module("Item Highlighter",
             "Marks newly picked-up items in your inventory and hotbar with an animated star.") {
    g_module.store(this, std::memory_order_release);
}

ItemHighlighterModule::~ItemHighlighterModule() {
    ItemHighlighterModule* expected = this;
    g_module.compare_exchange_strong(expected, nullptr, std::memory_order_acq_rel);
    clearRuntimeState();
}

void ItemHighlighterModule::onInit() {
    if (m_initialized) return;
    m_initialized = true;

    installNativeHooks();

    bedrocktools::events::bus().subscribe<bedrocktools::events::LocalPlayerTickEvent>(
        [](bedrocktools::events::LocalPlayerTickEvent& event) {
            auto* mod = g_module.load(std::memory_order_acquire);
            if (!mod || !mod->enabled) return;
            mod->onPlayerTick(event.player);
        });

    bedrocktools::events::bus().subscribe<bedrocktools::events::ScreenStateEvent>(
        [](bedrocktools::events::ScreenStateEvent& event) {
            if (event.screen != bedrocktools::events::ScreenKind::Container) return;
            auto* mod = g_module.load(std::memory_order_acquire);
            if (!mod) return;
            mod->onContainerScreenState(
                event.phase == bedrocktools::events::ScreenPhase::Opened,
                event.controller);
        });

    bedrocktools::events::bus().subscribe<bedrocktools::events::ContainerSlotSelectedEvent>(
        [](bedrocktools::events::ContainerSlotSelectedEvent& event) {
            if (event.afterSelection || event.cancelled()) return;
            auto* mod = g_module.load(std::memory_order_acquire);
            if (!mod || !mod->enabled) return;
            mod->onSlotSelected(event.collectionName, event.index, event.controller);
        });
}

void ItemHighlighterModule::onEnable() {
    installNativeHooks();
    clearRuntimeState();
}

void ItemHighlighterModule::onDisable() {
    clearRuntimeState();
}

ih::Config ItemHighlighterModule::snapshotConfig() const {
    std::lock_guard lock(m_configMutex);
    return ih::Config{
        clearOnClose,
        clearOnHover,
        clearOnSelect,
        showOnHotbar,
        useItemNameColor,
        ih::safeIconPosition(iconPosition),
    };
}

bool ItemHighlighterModule::hasMarkedSlots() const noexcept {
    return m_hasMarked.load(std::memory_order_acquire);
}

void ItemHighlighterModule::setHasMarked(bool value) noexcept {
    m_hasMarked.store(value, std::memory_order_release);
}

bool ItemHighlighterModule::isContainerOpen() const noexcept {
    std::lock_guard lock(g_trackerMutex);
    return g_containerActivity.isOpen(steadyNowMs());
}

void ItemHighlighterModule::clearRuntimeState() {
    {
        std::lock_guard lock(g_trackerMutex);
        g_tracker.reset();
        g_containerActivity.reset();
        g_activeContainers.clear();
        g_trackedPlayer = nullptr;
        g_trackedLevel = nullptr;
        g_sharedState = SharedRenderState{};
    }
    clearAllFrameBuffers();
    m_hasMarked.store(false, std::memory_order_release);
    m_containerOpen.store(false, std::memory_order_release);
}

void ItemHighlighterModule::observeContainerController(void* controller) {
    if (!isValidPtr(controller)) return;
    const std::uint64_t nowMs = steadyNowMs();
    std::lock_guard lock(g_trackerMutex);
    auto it = std::find(g_activeContainers.begin(), g_activeContainers.end(), controller);
    if (it == g_activeContainers.end()) {
        g_activeContainers.push_back(controller);
    } else if (it + 1 != g_activeContainers.end()) {
        g_activeContainers.erase(it);
        g_activeContainers.push_back(controller);
    }
    g_containerActivity.onControllerObserved(nowMs);
    m_containerOpen.store(true, std::memory_order_release);
}

void ItemHighlighterModule::onContainerScreenState(bool opened, void* controller) {
    const ih::Config cfg = snapshotConfig();
    const std::uint64_t nowMs = steadyNowMs();
    bool closedAll = false;
    {
        std::lock_guard lock(g_trackerMutex);
        if (opened) {
            if (isValidPtr(controller)) {
                auto it = std::find(g_activeContainers.begin(), g_activeContainers.end(), controller);
                if (it == g_activeContainers.end()) g_activeContainers.push_back(controller);
            }
            g_containerActivity.onControllerObserved(nowMs);
            m_containerOpen.store(true, std::memory_order_release);
        } else {
            if (isValidPtr(controller)) {
                g_activeContainers.erase(
                    std::remove(g_activeContainers.begin(), g_activeContainers.end(), controller),
                    g_activeContainers.end());
            } else {
                g_activeContainers.clear();
            }
            if (g_activeContainers.empty()) {
                closedAll = g_containerActivity.onControllerClosed(nowMs);
                m_containerOpen.store(false, std::memory_order_release);
                g_tracker.onContainerClosed(cfg);
                g_sharedState.marked = g_tracker.markedSnapshot();
            }
        }
        m_hasMarked.store(g_tracker.anyMarked(), std::memory_order_release);
    }
    if (closedAll) {
        clearAllFrameBuffers();
    }
}

void ItemHighlighterModule::onSlotSelected(std::string_view collectionName, int index, void* controller) {
    const std::uint64_t nowMs = steadyNowMs();
    std::lock_guard lock(g_trackerMutex);
    if (isValidPtr(controller)) {
        auto it = std::find(g_activeContainers.begin(), g_activeContainers.end(), controller);
        if (it == g_activeContainers.end()) g_activeContainers.push_back(controller);
        g_containerActivity.onControllerObserved(nowMs);
        m_containerOpen.store(true, std::memory_order_release);
    } else {
        g_containerActivity.onContainerInteraction(nowMs);
    }
    g_tracker.onSlotClicked(collectionName, index);
    g_sharedState.marked = g_tracker.markedSnapshot();
    m_hasMarked.store(g_tracker.anyMarked(), std::memory_order_release);
}

void ItemHighlighterModule::onPlayerTick(void* localPlayer) {
    if (!isValidPtr(localPlayer)) return;

    void* level = nullptr;
    readField(localPlayer, offsets::Actor::mLevel, level);

    std::array<ih::SlotSnapshot, ih::TotalInventorySlots> current{};
    std::array<void*, ih::TotalInventorySlots> stackPtrs{};
    int selectedSlot = -1;
    if (!readPlayerInventory(localPlayer, current, stackPtrs, selectedSlot)) {
        return;
    }

    const ih::Config cfg = snapshotConfig();
    const std::uint64_t nowMs = steadyNowMs();

    std::array<bool, ih::TotalInventorySlots> markedAfter{};
    std::array<bool, ih::TotalInventorySlots> needColorCompute{};
    {
        std::lock_guard lock(g_trackerMutex);
        if (localPlayer != g_trackedPlayer || level != g_trackedLevel) {
            g_tracker.reset();
            g_containerActivity.reset();
            g_activeContainers.clear();
            g_trackedPlayer = localPlayer;
            g_trackedLevel = level;
            g_sharedState = SharedRenderState{};
            m_containerOpen.store(false, std::memory_order_release);
        }

        const bool suppressNewMarks = g_containerActivity.shouldSuppressNewMarks(nowMs);
        m_containerOpen.store(g_containerActivity.isOpen(nowMs), std::memory_order_release);

        const auto markedBefore = g_tracker.markedSnapshot();
        const auto prevInv = g_sharedState.inventory;
        g_tracker.onTick(current, selectedSlot, suppressNewMarks, cfg);
        markedAfter = g_tracker.markedSnapshot();

        for (std::size_t i = 0; i < ih::TotalInventorySlots; ++i) {
            if (markedAfter[i] && (!markedBefore[i] || prevInv[i].itemPtr != current[i].itemPtr)) {
                needColorCompute[i] = true;
            }
        }

        g_sharedState.marked = markedAfter;
        g_sharedState.inventory = current;
        g_sharedState.hasValidInventory = true;
        m_hasMarked.store(g_tracker.anyMarked(), std::memory_order_release);
    }

    // Compute item name/rarity colors on the game thread only when a slot is
    // newly marked or changes item, keeping the UI render thread allocation-free.
    for (std::size_t i = 0; i < ih::TotalInventorySlots; ++i) {
        if (!needColorCompute[i] || !stackPtrs[i]) continue;
        const std::uint32_t rgb = computeStackNameColorRgb(stackPtrs[i]);
        std::lock_guard lock(g_trackerMutex);
        if (g_sharedState.inventory[i].itemPtr == current[i].itemPtr) {
            g_sharedState.itemRgb[i] = rgb;
        }
    }
}

void ItemHighlighterModule::loadConfig(const nlohmann::json& j) {
    Module::loadConfig(j);
    std::lock_guard lock(m_configMutex);
    if (j.contains("clearOnClose")) {
        try { clearOnClose = j["clearOnClose"].get<bool>(); } catch (...) {}
    }
    if (j.contains("clearOnHover")) {
        try { clearOnHover = j["clearOnHover"].get<bool>(); } catch (...) {}
    }
    if (j.contains("clearOnSelect")) {
        try { clearOnSelect = j["clearOnSelect"].get<bool>(); } catch (...) {}
    }
    if (j.contains("showOnHotbar")) {
        try { showOnHotbar = j["showOnHotbar"].get<bool>(); } catch (...) {}
    }
    if (j.contains("useItemNameColor")) {
        try { useItemNameColor = j["useItemNameColor"].get<bool>(); } catch (...) {}
    }
    if (j.contains("iconPosition")) {
        try {
            if (j["iconPosition"].is_string()) {
                iconPosition = ih::iconPositionIndex(j["iconPosition"].get<std::string>(), iconPosition);
            } else if (j["iconPosition"].is_number_integer()) {
                iconPosition = ih::safeIconPosition(j["iconPosition"].get<int>());
            }
        } catch (...) {}
    }
}

void ItemHighlighterModule::saveConfig(nlohmann::json& j) {
    Module::saveConfig(j);
    std::lock_guard lock(m_configMutex);
    j["clearOnClose"] = clearOnClose;
    j["clearOnHover"] = clearOnHover;
    j["clearOnSelect"] = clearOnSelect;
    j["showOnHotbar"] = showOnHotbar;
    j["useItemNameColor"] = useItemNameColor;
    j["iconPosition"] = ih::iconPositionRadioValue(iconPosition);
}
