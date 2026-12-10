#include "huditems.hpp"

#include "core/memory/Hooks.hpp"

#include <bedrocktools/memory/Signatures.hpp>
#include <bedrocktools/sdk/SafeMemory.hpp>
#include <bedrocktools/sdk/input/MoveInput.hpp>
#include <bedrocktools/sdk/world/EquipmentComponent.hpp>
#include <pl/ModMenu.hpp>
#include <pl/memory/Vtable.hpp>

#if defined(__ANDROID__)
#include <android/log.h>
#define HUDITEMS_LOG(...) __android_log_print(ANDROID_LOG_INFO, "BedrockToolsPlusHUD", __VA_ARGS__)
#else
#define HUDITEMS_LOG(...) ((void)0)
#endif

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <mutex>
#include <string_view>

namespace bedrocktools::huditems {
namespace {

namespace offsets = bedrocktools::sdk::offsets;

constexpr std::size_t MaxContainerSlots = 64;
constexpr float VanillaItemSize = 16.0f;
constexpr const char* MinecraftLibrary = "libminecraftpe.so";

// ItemRenderer::renderGuiItemNew "mode" argument: 1 is the regular icon,
// 20 is the pass used by the dyed-leather opacity fix (see IconPainter).
constexpr float RegularItemMode = 1.0f;
constexpr float OpacityFixItemMode = 20.0f;
constexpr float OpacityFixHudOpacity = 90.0f;

// ScreenContext -> shader constant buffers -> HUD_OPACITY constant.
constexpr std::size_t ScreenContextShaderConstants = 0x20;
constexpr std::size_t ShaderConstantsHudOpacity = 0x150;
constexpr std::size_t ShaderConstantData = 0x30;
constexpr std::size_t ShaderConstantDirty = 0x29;

struct RectangleArea {
    float x0;
    float x1;
    float y0;
    float y1;
};

struct Color {
    float r;
    float g;
    float b;
    float a;
};

class HashedString {
public:
    std::uint64_t hash;
    std::string value;
    mutable const HashedString* lastMatch;

    explicit HashedString(const char* text)
        : hash(computeHash(text ? std::string_view(text) : std::string_view())),
          value(text ? text : ""),
          lastMatch(nullptr) {}

private:
    static std::uint64_t computeHash(std::string_view text) {
        if (text.empty()) return 0;
        constexpr std::uint64_t offset = 0xCBF29CE484222325ULL;
        constexpr std::uint64_t prime = 0x100000001B3ULL;
        std::uint64_t result = offset;
        for (char character : text) {
            result = static_cast<std::uint64_t>(static_cast<unsigned char>(character)) ^ (prime * result);
        }
        return result;
    }
};

using ActorGetOffhandSlotFn = const void* (*)(const void*);
using HudCameraRendererFn = void (*)(void*, void*, void*, void*, int);
using BaseActorRenderContextCtorFn = void (*)(void*, void*, void*, void*);

// The upstream ArmorHUD reads player equipment wear from the "Damage" int
// tag in ItemStackBase's user data, rather than its auxiliary damage value.
struct NbtTreeKey {
    const char* data;
    std::size_t len;
};
using NbtTreeFindFn = void* (*)(void*, const NbtTreeKey*);
using ItemStackBaseGetDamageValueFn = short (*)(void*);
using ItemStackBaseGetRawNameIdFn = std::string (*)(void*);
using ItemRendererRenderGuiItemNewFn = std::uint64_t (*)(
    void*, void*, void*, unsigned int, unsigned char, std::uint64_t,
    float, float, float, float, float);
using MinecraftUIRenderContextFillRectangleFn = void (*)(
    void*, const RectangleArea&, const Color&, float);

ActorGetOffhandSlotFn actorGetOffhandSlot = nullptr;
BaseActorRenderContextCtorFn baseActorRenderContextCtor = nullptr;
NbtTreeFindFn nbtTreeFind = nullptr;
ItemStackBaseGetDamageValueFn itemStackBaseGetDamageValue = nullptr;
ItemStackBaseGetRawNameIdFn itemStackBaseGetRawNameId = nullptr;
ItemRendererRenderGuiItemNewFn itemRendererRenderGuiItemNew = nullptr;
bool functionsResolved = false;

struct ListenerEntry {
    RenderListener listener = nullptr;
    void* user = nullptr;
};

// Fixed capacity so the render thread never allocates while copying the list.
constexpr std::size_t MaxListeners = 8;
std::mutex listenerMutex;
std::array<ListenerEntry, MaxListeners> listeners{};
std::size_t listenerCount = 0;
HudCameraRendererFn hudCameraRendererOriginal = nullptr;
bedrocktools::hooks::Handle hudRendererHook = nullptr;

void** getVtable(void* object) {
    return object ? *reinterpret_cast<void***>(object) : nullptr;
}

template <class T>
T read(const void* object, std::size_t offset) {
    return *reinterpret_cast<const T*>(static_cast<const std::byte*>(object) + offset);
}

void hudCameraRendererDetour(void* self, void* context, void* client, void* value, int pass) {
    static std::atomic_bool reportedFirstPass{false};
    if (!reportedFirstPass.exchange(true, std::memory_order_relaxed)) {
        HUDITEMS_LOG("HudCameraRenderer detour reached (context=%p client=%p)", context, client);
    }
    if (hudCameraRendererOriginal) hudCameraRendererOriginal(self, context, client, value, pass);
    std::array<ListenerEntry, MaxListeners> snapshot{};
    std::size_t count = 0;
    {
        std::lock_guard lock(listenerMutex);
        snapshot = listeners;
        count = listenerCount;
    }
    for (std::size_t i = 0; i < count; ++i) snapshot[i].listener(context, client, snapshot[i].user);
}

void installHook() {
    if (hudRendererHook) return;
    // Prefer the exact virtual target used by live HudCameraRenderer objects.
    // A unique signature match is not enough to prove that the matched body is
    // the active vtable implementation on this build; keep it as the fallback
    // when RTTI is stripped or unavailable.
    const std::uintptr_t vtableTarget = pl::memory::resolveVtableFunction(
        "17HudCameraRenderer",
        offsets::VTable::HudCameraRendererRender,
        MinecraftLibrary);
    const std::uintptr_t signatureTarget = bedrocktools::memory::resolve(
        bedrocktools::memory::SignatureId::HudCameraRendererRender);
    const bool usedVtable = vtableTarget != 0;
    const std::uintptr_t hudRenderer = usedVtable ? vtableTarget : signatureTarget;
    if (!hudRenderer) {
        static std::atomic_bool reportedMissingTarget{false};
        if (!reportedMissingTarget.exchange(true, std::memory_order_relaxed)) {
            HUDITEMS_LOG("HudCameraRenderer target unresolved (signature and RTTI lookup both returned null)");
        }
        return;
    }
    hudRendererHook = bedrocktools::hooks::install(
        reinterpret_cast<void*>(hudRenderer),
        reinterpret_cast<void*>(hudCameraRendererDetour),
        reinterpret_cast<void**>(&hudCameraRendererOriginal));
    if (hudRendererHook) {
        HUDITEMS_LOG("HudCameraRenderer hook installed via %s at %p (vtable=%p signature=%p)",
                     usedVtable ? "RTTI vtable" : "signature", reinterpret_cast<void*>(hudRenderer),
                     reinterpret_cast<void*>(vtableTarget), reinterpret_cast<void*>(signatureTarget));
    } else {
        static std::atomic_bool reportedHookFailure{false};
        if (!reportedHookFailure.exchange(true, std::memory_order_relaxed)) {
            HUDITEMS_LOG("HudCameraRenderer hook install failed at %p", reinterpret_cast<void*>(hudRenderer));
        }
    }
}

void* getMinecraftGame(void* client) {
    if (!client) return nullptr;
    void** vtable = getVtable(client);
    if (vtable && vtable[offsets::VTable::ClientInstanceGetMinecraftGame]) {
        void* game = reinterpret_cast<void* (*)(void*)>(
            vtable[offsets::VTable::ClientInstanceGetMinecraftGame])(client);
        if (game) return game;
    }
    return read<void*>(client, offsets::ShulkerPreview::ClientInstanceMinecraftGame);
}

unsigned int getItemAnimationFrame(void* item, void* localPlayer, void* stack) {
    if (!item || !localPlayer || !stack) return 0;
    void** vtable = getVtable(item);
    if (!vtable || !vtable[offsets::VTable::ItemGetAnimationFrameFor]) return 0;
    using Fn = unsigned int (*)(void*, void*, int, void*, int);
    return reinterpret_cast<Fn>(vtable[offsets::VTable::ItemGetAnimationFrameFor])(item, localPlayer, 0, stack, 1);
}

RectangleArea getFullClippingRectangle(void* context) {
    RectangleArea result{};
    void** vtable = getVtable(context);
    if (!vtable || !vtable[offsets::VTable::MinecraftUIRenderContextGetFullClippingRectangle]) return result;
    using Fn = RectangleArea (*)(void*);
    return reinterpret_cast<Fn>(vtable[offsets::VTable::MinecraftUIRenderContextGetFullClippingRectangle])(context);
}

bool validRectangle(const RectangleArea& area) {
    return std::isfinite(area.x0) && std::isfinite(area.x1) &&
           std::isfinite(area.y0) && std::isfinite(area.y1) &&
           area.x1 > area.x0 && area.y1 > area.y0;
}

void flushImages(void* context) {
    void** vtable = getVtable(context);
    if (!vtable || !vtable[offsets::VTable::MinecraftUIRenderContextFlushImages]) return;
    using Fn = void (*)(void*, const Color&, float, const HashedString&);
    static const HashedString material("ui_flush");
    static constexpr Color color{1.0f, 1.0f, 1.0f, 1.0f};
    reinterpret_cast<Fn>(vtable[offsets::VTable::MinecraftUIRenderContextFlushImages])(context, color, 1.0f, material);
}

void setHudOpacity(void* context, float opacity) {
    if (!context) return;
    void* screenContext = read<void*>(context, offsets::ShulkerPreview::MinecraftUIRenderContextScreenContext);
    if (!screenContext) return;
    auto* constantBuffers = read<std::byte*>(screenContext, ScreenContextShaderConstants);
    if (!constantBuffers) return;
    auto* shaderConstantBuffer = read<std::byte*>(constantBuffers, ShaderConstantsHudOpacity);
    if (!shaderConstantBuffer) return;
    auto* opacityPtr = read<float*>(shaderConstantBuffer, ShaderConstantData);
    if (!opacityPtr) return;
    if (*opacityPtr != opacity) {
        *opacityPtr = opacity;
        *reinterpret_cast<std::uint8_t*>(shaderConstantBuffer + ShaderConstantDirty) = 1;
    }
}

void destroyBaseActorRenderContext(void* context) {
    void** vtable = getVtable(context);
    if (vtable && vtable[0]) reinterpret_cast<void (*)(void*)>(vtable[0])(context);
}

ActorEquipmentComponent* getEquipment(void* player) {
    if (!player) return nullptr;
    auto* context = reinterpret_cast<EntityContext*>(
        reinterpret_cast<std::uintptr_t>(player) + offsets::Actor::mEntityContext);
    return context->tryGetComponent<ActorEquipmentComponent>();
}

} // namespace

void initialize() {
    if (!actorGetOffhandSlot) {
        actorGetOffhandSlot = reinterpret_cast<ActorGetOffhandSlotFn>(
            bedrocktools::memory::resolve(bedrocktools::memory::SignatureId::ActorGetOffhandSlot));
    }
    // Optional inspection signatures can become available after the renderer;
    // retry them independently instead of latching their absence forever.
    if (!nbtTreeFind) {
        nbtTreeFind = reinterpret_cast<NbtTreeFindFn>(
            bedrocktools::memory::resolve(bedrocktools::memory::SignatureId::NbtTreeFind));
    }
    if (!itemStackBaseGetDamageValue) {
        itemStackBaseGetDamageValue = reinterpret_cast<ItemStackBaseGetDamageValueFn>(
            bedrocktools::memory::resolve(bedrocktools::memory::SignatureId::ItemStackBaseGetDamageValue));
    }
    if (!functionsResolved) {
        baseActorRenderContextCtor = reinterpret_cast<BaseActorRenderContextCtorFn>(
            bedrocktools::memory::resolve(bedrocktools::memory::SignatureId::BaseActorRenderContextCtor));
        itemStackBaseGetRawNameId = reinterpret_cast<ItemStackBaseGetRawNameIdFn>(
            bedrocktools::memory::resolve(bedrocktools::memory::SignatureId::ItemStackBaseGetRawNameId));
        itemRendererRenderGuiItemNew = reinterpret_cast<ItemRendererRenderGuiItemNewFn>(
            bedrocktools::memory::resolve(bedrocktools::memory::SignatureId::ItemRendererRenderGuiItemNew));
        functionsResolved = baseActorRenderContextCtor && itemRendererRenderGuiItemNew;
    }
    installHook();
}

void retryInitialization() {
    // onFrame() runs once per active module per game frame. Keep retries
    // infrequent: the initial onInit() remains immediate, while delayed
    // renderer/signature availability is picked up shortly after activation.
    constexpr std::uint32_t RetryEveryCallbacks = 60;
    static std::atomic<std::uint32_t> callbackCounter{0};
    if (callbackCounter.fetch_add(1, std::memory_order_relaxed) % RetryEveryCallbacks ==
        RetryEveryCallbacks - 1) {
        initialize();
    }
}

bool addRenderListener(RenderListener listener, void* user) {
    if (!listener) return false;
    installHook();
    std::lock_guard lock(listenerMutex);
    for (std::size_t i = 0; i < listenerCount; ++i) {
        if (listeners[i].listener == listener && listeners[i].user == user) return hudRendererHook != nullptr;
    }
    if (listenerCount >= MaxListeners) return false;
    listeners[listenerCount++] = {listener, user};
    return hudRendererHook != nullptr;
}

void removeRenderListener(RenderListener listener, void* user) {
    std::lock_guard lock(listenerMutex);
    for (std::size_t i = 0; i < listenerCount; ++i) {
        if (listeners[i].listener != listener || listeners[i].user != user) continue;
        for (std::size_t j = i + 1; j < listenerCount; ++j) listeners[j - 1] = listeners[j];
        listeners[--listenerCount] = {};
        return;
    }
}

void* getLocalPlayer(void* client) {
    void** vtable = getVtable(client);
    if (!vtable || !vtable[offsets::VTable::ClientInstanceGetLocalPlayer]) return nullptr;
    return reinterpret_cast<void* (*)(void*)>(vtable[offsets::VTable::ClientInstanceGetLocalPlayer])(client);
}

void* getCarriedItem(void* player) {
    void** vtable = getVtable(player);
    if (!vtable || !vtable[offsets::VTable::PlayerGetCarriedItem]) return nullptr;
    return reinterpret_cast<void* (*)(void*)>(vtable[offsets::VTable::PlayerGetCarriedItem])(player);
}

ContainerSlots containerSlots(void* container) {
    ContainerSlots slots;
    if (!container) return slots;
    const auto begin = read<std::uintptr_t>(container, offsets::Inventory::FillingContainerItems);
    const auto end = read<std::uintptr_t>(container, offsets::Inventory::FillingContainerItems + sizeof(void*));
    if (!begin || end < begin || begin % alignof(void*) != 0) return slots;
    const auto span = end - begin;
    if (span % offsets::Inventory::ItemStackSize != 0) return slots;
    const auto count = span / offsets::Inventory::ItemStackSize;
    if (count == 0 || count > MaxContainerSlots) return slots;
    slots.begin = begin;
    slots.count = static_cast<std::size_t>(count);
    return slots;
}

namespace {

constexpr std::size_t ArmorContainerScanBytes = 0x300;
constexpr std::size_t MaxDiscoveredArmorSlots = 16;
constexpr std::size_t UnknownArmorItemsOffset = static_cast<std::size_t>(-1);

bool validateArmorItemsAt(
    void* container, std::size_t itemsOffset, bool requireOccupied,
    ContainerSlots& result, std::size_t& occupied) {
    result = {};
    occupied = 0;
    std::uintptr_t begin = 0;
    std::uintptr_t end = 0;
    if (!bedrocktools::sdk::safemem::read(container, itemsOffset, begin) ||
        !bedrocktools::sdk::safemem::read(container, itemsOffset + sizeof(void*), end) ||
        !bedrocktools::sdk::safemem::plausibleAddress(reinterpret_cast<void*>(begin), alignof(void*)) ||
        end <= begin) {
        return false;
    }

    const std::uintptr_t span = end - begin;
    if (span % offsets::Inventory::ItemStackSize != 0) return false;
    const std::size_t count = static_cast<std::size_t>(span / offsets::Inventory::ItemStackSize);
    if (count < 4 || count > MaxDiscoveredArmorSlots) return false;

    // Validate the candidate against the actual ItemStacks rather than trusting
    // a coincidental begin/end pointer pair elsewhere in the container object.
    for (std::size_t index = 0; index < count; ++index) {
        void* stack = reinterpret_cast<void*>(begin + index * offsets::Inventory::ItemStackSize);
        void* counter = nullptr;
        std::uint8_t stackSize = 0;
        if (!bedrocktools::sdk::safemem::read(stack, offsets::Inventory::ItemStackItemCounter, counter) ||
            !bedrocktools::sdk::safemem::read(stack, offsets::Inventory::ItemStackCount, stackSize) ||
            stackSize > 64) {
            return false;
        }
        if (stackSize == 0) continue;
        if (!bedrocktools::sdk::safemem::plausibleAddress(counter, alignof(void*))) return false;
        void* item = nullptr;
        if (!bedrocktools::sdk::safemem::read(
                counter, offsets::ShulkerPreview::SharedCounterPointer, item) ||
            !bedrocktools::sdk::safemem::plausibleAddress(item, alignof(void*))) {
            return false;
        }
        ++occupied;
    }

    if (requireOccupied && occupied == 0) return false;
    result.begin = begin;
    result.count = count;
    return true;
}

ContainerSlots armorContainerSlots(void* container) {
    if (!container) return {};
    const ContainerSlots standard = containerSlots(container);
    if (standard.count >= 4) return standard;

    static std::atomic<std::size_t> discoveredOffset{UnknownArmorItemsOffset};
    std::size_t offset = discoveredOffset.load(std::memory_order_acquire);
    if (offset != UnknownArmorItemsOffset) {
        ContainerSlots discovered;
        std::size_t occupied = 0;
        if (validateArmorItemsAt(container, offset, false, discovered, occupied)) return discovered;
        discoveredOffset.store(UnknownArmorItemsOffset, std::memory_order_release);
    }

    // The armor and hand equipment containers share the FillingContainer
    // implementation on known builds, but its vector member can move between
    // Bedrock releases. If the known offset fails, locate only a bounded,
    // structurally valid ItemStack array; do not read guessed slots directly.
    static std::atomic<std::uint32_t> scanAttempts{0};
    if (scanAttempts.fetch_add(1, std::memory_order_relaxed) % 120 != 0) return {};
    for (std::size_t candidate = 0;
         candidate + 2 * sizeof(void*) <= ArmorContainerScanBytes;
         candidate += alignof(void*)) {
        if (candidate == offsets::Inventory::FillingContainerItems) continue;
        ContainerSlots discovered;
        std::size_t occupied = 0;
        if (!validateArmorItemsAt(container, candidate, true, discovered, occupied)) continue;
        discoveredOffset.store(candidate, std::memory_order_release);
        HUDITEMS_LOG(
            "Armor container vector discovered at offset 0x%zx (slots=%zu occupied=%zu; expected 0x%zx)",
            candidate, discovered.count, occupied, offsets::Inventory::FillingContainerItems);
        return discovered;
    }
    return {};
}

} // namespace

ContainerSlots playerInventory(void* player) {
    if (!player) return {};
    void* proxy = read<void*>(player, offsets::Inventory::PlayerInventory);
    if (!proxy) return {};
    void* container = read<void*>(proxy, offsets::Inventory::PlayerInventoryContainer);
    return containerSlots(container);
}

EquipmentStacks getEquipmentStacks(void* player) {
    EquipmentStacks stacks;
    if (!player) return stacks;

    [[maybe_unused]] auto* entityContext =
        reinterpret_cast<const std::byte*>(player) + offsets::Actor::mEntityContext;
    ActorEquipmentComponent* equipment = getEquipment(player);
    static std::atomic<std::uint32_t> missingComponentSamples{0};
    static std::atomic_bool reportedComponentFound{false};
    const bool reportLayout = equipment
        ? !reportedComponentFound.exchange(true, std::memory_order_relaxed)
        : missingComponentSamples.fetch_add(1, std::memory_order_relaxed) % 300 == 0;

    if (equipment) {
        const ContainerSlots armor = armorContainerSlots(equipment->armorContainer);
        const ContainerSlots hands = containerSlots(equipment->hand);
        if (reportLayout) {
            std::uintptr_t armorBegin = 0;
            std::uintptr_t armorEnd = 0;
            if (equipment->armorContainer) {
                armorBegin = read<std::uintptr_t>(equipment->armorContainer, offsets::Inventory::FillingContainerItems);
                armorEnd = read<std::uintptr_t>(
                    equipment->armorContainer, offsets::Inventory::FillingContainerItems + sizeof(void*));
            }
            const std::uintptr_t armorSpan = armorEnd >= armorBegin ? armorEnd - armorBegin : 0;
            [[maybe_unused]] const std::size_t rawArmorCount =
                armorSpan % offsets::Inventory::ItemStackSize == 0
                    ? armorSpan / offsets::Inventory::ItemStackSize
                    : 0;
            HUDITEMS_LOG(
                "Equipment component found: player=%p context=%p registry=%p enttRegistry=%p component=%p hand=%p armor=%p",
                player, entityContext,
                reinterpret_cast<void*>(read<std::uintptr_t>(entityContext, 0)),
                reinterpret_cast<void*>(read<std::uintptr_t>(entityContext, sizeof(void*))),
                equipment, equipment->hand, equipment->armorContainer);
            HUDITEMS_LOG(
                "Equipment containers: armor begin=%p end=%p span=0x%zx stride=0x%zx rawCount=%zu acceptedCount=%zu; hand acceptedCount=%zu",
                reinterpret_cast<void*>(armorBegin), reinterpret_cast<void*>(armorEnd), armorSpan,
                offsets::Inventory::ItemStackSize, rawArmorCount, armor.count, hands.count);
        }

        if (armor.count >= 4) {
            for (std::size_t i = 0; i < 4; ++i) stacks.armor[i] = armor.stack(i);
            stacks.armorContainerRead = true;
        }
        // The hand container holds both hands: slot 0 is the main hand and
        // slot 1 the offhand. This is how the upstream ArmorHUD reads the
        // offhand, and it works without any signature resolution, so it is
        // tried first. The Actor accessor below stays as a fallback for game
        // versions whose hand container does not expose this layout.
        if (hands.count >= 2) stacks.offhand = hands.stack(1);
    } else if (reportLayout) {
        HUDITEMS_LOG(
            "Equipment component not found: player=%p context=%p registry=%p enttRegistry=%p",
            player, entityContext,
            reinterpret_cast<void*>(read<std::uintptr_t>(entityContext, 0)),
            reinterpret_cast<void*>(read<std::uintptr_t>(entityContext, sizeof(void*))));
    }
    if (!stacks.offhand && actorGetOffhandSlot) {
        stacks.offhand = const_cast<void*>(actorGetOffhandSlot(player));
    }
    stacks.mainhand = getCarriedItem(player);
    return stacks;
}

void* stackItem(void* stack) {
    if (!stack) return nullptr;
    void* counter = read<void*>(stack, offsets::ShulkerPreview::ItemStackBaseItem);
    if (!counter) return nullptr;
    return read<void*>(counter, offsets::ShulkerPreview::SharedCounterPointer);
}

std::uint8_t stackCount(void* stack) {
    if (!stack) return 0;
    return read<std::uint8_t>(stack, offsets::Inventory::ItemStackCount);
}

int stackDamage(void* stack) {
    if (!stack) return 0;

    // Match upstream ArmorHUD's player-stack path. An absent compound or tag
    // means zero wear; do not confuse the item's auxiliary value with damage.
    if (nbtTreeFind) {
        auto* compound = read<std::byte*>(stack, offsets::ShulkerPreview::ItemStackBaseUserData);
        if (!compound) return 0;
        const NbtTreeKey key{"Damage", 6};
        void* node = nbtTreeFind(compound + offsets::ShulkerPreview::CompoundTagTreeRoot, &key);
        if (!node || node == compound + offsets::ShulkerPreview::CompoundTagTreeEnd) return 0;
        if (read<std::uint32_t>(node, offsets::ShulkerPreview::NbtNodeType) != 3) return 0;
        return std::max(0, static_cast<int>(read<std::int32_t>(node, offsets::ShulkerPreview::NbtNodeNumericValue)));
    }

    // The accessor is used by upstream's shulker preview and can still work
    // on other stacks if the NBT lookup signature could not be resolved.
    return itemStackBaseGetDamageValue ? std::max(0, static_cast<int>(itemStackBaseGetDamageValue(stack))) : 0;
}

int itemMaxDamage(void* item) {
    void** vtable = getVtable(item);
    if (!vtable || !vtable[offsets::VTable::ItemGetMaxDamage]) return 0;
    return std::max(0, static_cast<int>(reinterpret_cast<short (*)(void*)>(vtable[offsets::VTable::ItemGetMaxDamage])(item)));
}

bool needsTextureOpacityPass(void* stack) {
    if (!stack || !itemStackBaseGetRawNameId) return false;
    const std::string name = itemStackBaseGetRawNameId(stack);
    return name == "leather_helmet" ||
           name == "leather_chestplate" ||
           name == "leather_leggings" ||
           name == "leather_boots" ||
           name == "firework_star" ||
           name == "leather_horse_armor";
}

HudMapping hudMapping(void* context) {
    HudMapping mapping;
    if (!context) return mapping;
    const pl::modmenu::HudSurfaceSize surface = pl::modmenu::getHudSurfaceSize();
    const RectangleArea full = getFullClippingRectangle(context);
    if (surface.width <= 0.0f || surface.height <= 0.0f || !validRectangle(full)) {
        static std::atomic_bool reportedInvalidMapping{false};
        if (!reportedInvalidMapping.exchange(true, std::memory_order_relaxed)) {
            HUDITEMS_LOG(
                "HUD coordinate mapping invalid: surface=%.1fx%.1f clip=(%.1f,%.1f)-(%.1f,%.1f)",
                surface.width, surface.height, full.x0, full.y0, full.x1, full.y1);
        }
        return mapping;
    }
    mapping.originX = full.x0;
    mapping.originY = full.y0;
    mapping.scaleX = (full.x1 - full.x0) / surface.width;
    mapping.scaleY = (full.y1 - full.y0) / surface.height;
    mapping.valid = std::isfinite(mapping.scaleX) && std::isfinite(mapping.scaleY) &&
                    mapping.scaleX > 0.0f && mapping.scaleY > 0.0f;
    if (!mapping.valid) {
        static std::atomic_bool reportedInvalidScale{false};
        if (!reportedInvalidScale.exchange(true, std::memory_order_relaxed)) {
            HUDITEMS_LOG("HUD coordinate scales invalid: x=%.4f y=%.4f", mapping.scaleX, mapping.scaleY);
        }
    }
    return mapping;
}

IconPainter::IconPainter(void* context, void* client, bool wantRender)
    : mContext(context), mClient(client) {
    if (!context || !client) return;
    mPlayer = getLocalPlayer(client);
    if (!mPlayer) return;

    // Mapping and rectangle fills only need MinecraftUIRenderContext. Keep them
    // available even when one of the version-sensitive ItemRenderer signatures
    // is missing, so slot backgrounds can distinguish a failed icon setup from
    // a render hook/context that never ran.
    mMapping = hudMapping(context);
    if (!mMapping.valid || !wantRender || !baseActorRenderContextCtor ||
        !itemRendererRenderGuiItemNew) {
        if (wantRender && mMapping.valid && (!baseActorRenderContextCtor || !itemRendererRenderGuiItemNew)) {
            static std::atomic_bool reportedMissingRendererFunctions{false};
            if (!reportedMissingRendererFunctions.exchange(true, std::memory_order_relaxed)) {
                HUDITEMS_LOG("IconPainter unavailable: BaseActorRenderContextCtor=%d ItemRendererRenderGuiItemNew=%d",
                             baseActorRenderContextCtor != nullptr, itemRendererRenderGuiItemNew != nullptr);
            }
        }
        return;
    }
    void* screenContext = read<void*>(context, offsets::ShulkerPreview::MinecraftUIRenderContextScreenContext);
    void* game = getMinecraftGame(client);
    if (!screenContext || !game) {
        static std::atomic_bool reportedMissingRenderContext{false};
        if (!reportedMissingRenderContext.exchange(true, std::memory_order_relaxed)) {
            HUDITEMS_LOG("IconPainter context incomplete: screenContext=%p game=%p client=%p",
                         screenContext, game, client);
        }
        return;
    }
    baseActorRenderContextCtor(mStorage, screenContext, client, game);
    mConstructed = true;
    mItemRenderer = *reinterpret_cast<void**>(mStorage + offsets::ShulkerPreview::BaseActorRenderContextItemRenderer);
    if (!mItemRenderer) {
        static std::atomic_bool reportedMissingItemRenderer{false};
        if (!reportedMissingItemRenderer.exchange(true, std::memory_order_relaxed)) {
            HUDITEMS_LOG("BaseActorRenderContext constructed, but ItemRenderer at offset 0x%zx is null",
                         offsets::ShulkerPreview::BaseActorRenderContextItemRenderer);
        }
    }
}

IconPainter::~IconPainter() {
    if (mInFixPass) endOpacityFixPass();
    if (mConstructed) destroyBaseActorRenderContext(mStorage);
    if (mDrewAny) flushImages(mContext);
}

bool IconPainter::paint(void* stack, void* item, float hudX, float hudY, float hudSize, float mode) {
    if (!mItemRenderer || !stack || !item || hudSize <= 0.0f) return false;
    const float x = mMapping.x(hudX);
    const float y = mMapping.y(hudY);
    const float width = hudSize * mMapping.scaleX;
    const float height = hudSize * mMapping.scaleY;
    const float iconSize = std::max(1.0f, std::min(width, height));
    if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(iconSize)) return false;
    const unsigned int animationFrame = getItemAnimationFrame(item, mPlayer, stack);
    itemRendererRenderGuiItemNew(
        mItemRenderer,
        mStorage,
        stack,
        animationFrame,
        0,
        0,
        x,
        y,
        1.0f,
        mode,
        iconSize / VanillaItemSize);
    return true;
}

bool IconPainter::draw(void* stack, void* item, float hudX, float hudY, float hudSize) {
    if (!paint(stack, item, hudX, hudY, hudSize, RegularItemMode)) return false;
    mDrewAny = true;
    return true;
}

bool IconPainter::fillRect(float hudX, float hudY, float hudW, float hudH, std::uint32_t color) {
    if (mInFixPass || !mContext || !mMapping.valid || hudW <= 0.0f || hudH <= 0.0f) return false;
    void** vtable = getVtable(mContext);
    if (!vtable || !vtable[offsets::VTable::MinecraftUIRenderContextFillRectangle]) return false;

    // Fills go through the game's own MinecraftUIRenderContext, so the
    // rectangle must use the same UI coordinates the icons are painted in.
    const RectangleArea area{
        mMapping.x(hudX),
        mMapping.x(hudX + hudW),
        mMapping.y(hudY),
        mMapping.y(hudY + hudH)};
    // Like flushImages()/drawText(), fillRectangle() blends with a separate
    // opacity argument rather than Color::a: the caller packs the alpha into
    // the top byte of `color` (see withOpacity), so it must be decoded and
    // handed over as that trailing float. Leaving Color::a at 1.0 keeps the
    // RGB untouched, so only the trailing opacity drives the transparency.
    const float opacity = static_cast<float>((color >> 24) & 0xFF) / 255.0f;
    const Color tint{
        static_cast<float>((color >> 16) & 0xFF) / 255.0f,
        static_cast<float>((color >> 8) & 0xFF) / 255.0f,
        static_cast<float>(color & 0xFF) / 255.0f,
        1.0f};
    reinterpret_cast<MinecraftUIRenderContextFillRectangleFn>(
        vtable[offsets::VTable::MinecraftUIRenderContextFillRectangle])(
        mContext, area, tint, opacity);
    // Like the icons, a queued fill only becomes visible when the image mesh
    // is flushed, so it counts as work for the destructor's flush.
    mDrewAny = true;
    return true;
}

bool IconPainter::supportsOpacityFix() const {
    return ready() && itemStackBaseGetRawNameId != nullptr;
}

void IconPainter::beginOpacityFixPass() {
    if (!supportsOpacityFix() || mInFixPass) return;
    setHudOpacity(mContext, OpacityFixHudOpacity);
    mInFixPass = true;
    mDrewFix = false;
}

bool IconPainter::drawOpacityFix(void* stack, void* item, float hudX, float hudY, float hudSize) {
    if (!mInFixPass) return false;
    if (!paint(stack, item, hudX, hudY, hudSize, OpacityFixItemMode)) return false;
    mDrewFix = true;
    return true;
}

void IconPainter::endOpacityFixPass() {
    if (!mInFixPass) return;
    if (mDrewFix) flushImages(mContext);
    setHudOpacity(mContext, 1.0f);
    mInFixPass = false;
    mDrewFix = false;
}

std::uint32_t parseColor(const std::string& value, std::uint32_t fallback) {
    if (value.empty()) return fallback;
    const std::string hex = value[0] == '#' ? value.substr(1) : value;
    try {
        if (hex.size() == 6) return 0xFF000000u | static_cast<std::uint32_t>(std::stoul(hex, nullptr, 16));
        if (hex.size() == 8) return static_cast<std::uint32_t>(std::stoul(hex, nullptr, 16));
    } catch (...) {
    }
    return fallback;
}

std::uint32_t withOpacity(std::uint32_t color, float opacity) {
    const auto alpha = static_cast<std::uint32_t>(std::clamp(opacity, 0.0f, 1.0f) * 255.0f);
    return (alpha << 24) | (color & 0x00FFFFFFu);
}

} // namespace bedrocktools::huditems
