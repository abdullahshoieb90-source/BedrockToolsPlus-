#include "trajectory.hpp"
#include "blockoutline_geometry.hpp"
#include "hitbox_interp.hpp"
#include "thick_lines.hpp"

#include "core/RenderState.hpp"
#include "core/memory/Hooks.hpp"
#include <bedrocktools/events/EventBus.hpp>
#include <bedrocktools/events/LocalPlayerTickEvent.hpp>
#include <bedrocktools/events/ScreenStateEvent.hpp>
#include <bedrocktools/memory/Signatures.hpp>
#include <bedrocktools/sdk/Offsets.hpp>
#include <bedrocktools/sdk/Types.hpp>
#include <pl/memory/Vtable.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace {

namespace off = bedrocktools::sdk::offsets;
using bedrocktools::sdk::AABB;
using bedrocktools::sdk::BlockPos;
using bedrocktools::sdk::Vec2;
using bedrocktools::sdk::Vec3;
using Clock = std::chrono::steady_clock;

constexpr const char* kMinecraftLibrary = "libminecraftpe.so";
constexpr std::uintptr_t kTbiAddressMask = 0x00FFFFFFFFFFFFFFULL;
constexpr auto kSnapshotMaxAge = std::chrono::milliseconds(350);
constexpr float kEntityScanRadius = 96.0f;
constexpr std::size_t kMaxScannedEntities = 96;
constexpr std::size_t kMaxEnchantEntries = 16;

struct DistanceSortedActor {
    void* mActor;
    float mDistance;
    float _pad;
};

struct ActorVec {
    DistanceSortedActor* begin;
    DistanceSortedActor* end;
    DistanceSortedActor* cap;
};

struct BlockPosI {
    int x;
    int y;
    int z;
};

struct NbtTreeKey {
    const char* data;
    std::size_t len;
};

struct HashedString {
    std::uint64_t hash = 0;
    std::string value;
    mutable const HashedString* lastMatch = nullptr;

    explicit HashedString(const char* text) : value(text ? text : "") {
        if (value.empty()) return;
        constexpr std::uint64_t kOffset = 0xCBF29CE484222325ULL;
        constexpr std::uint64_t kPrime = 0x100000001B3ULL;
        hash = kOffset;
        for (char ch : value) {
            hash = static_cast<std::uint64_t>(static_cast<unsigned char>(ch)) ^ (kPrime * hash);
        }
    }
};

// Non-owning mirror of Bedrock's MaterialPtr; user-provided destructor matches
// the game's non-trivial return ABI without destroying game-owned materials.
struct MaterialPtr {
    void* data[2]{nullptr, nullptr};

    MaterialPtr() = default;
    MaterialPtr(const MaterialPtr&) = delete;
    MaterialPtr& operator=(const MaterialPtr&) = delete;

    MaterialPtr(MaterialPtr&& other) noexcept : data{other.data[0], other.data[1]} {
        other.data[0] = nullptr;
        other.data[1] = nullptr;
    }

    MaterialPtr& operator=(MaterialPtr&& other) noexcept {
        if (this != &other) {
            data[0] = other.data[0];
            data[1] = other.data[1];
            other.data[0] = nullptr;
            other.data[1] = nullptr;
        }
        return *this;
    }

    ~MaterialPtr() {}
    explicit operator bool() const { return data[0] != nullptr; }
};

using TessellatorBeginFn = void (*)(void*, void*, int, int, int);
using TessellatorColorFn = void (*)(void*, float, float, float, float);
using TessellatorVertexFn = void (*)(void*, float, float, float);
using RenderMeshImmediatelyFn = void (*)(void*, void*, void*, char*);
using RenderLevelFn = void (*)(void*, void*, void*);
using ServerPlayerNormalTickFn = void (*)(void*);
using ServerPlayerDtorFn = void* (*)(void*);
using LevelDtorFn = void* (*)(void*);

using FetchNearbyFn = ActorVec (*)(void* actor, Vec3* extent, int actorType);
using ActorIsPlayerFn = bool (*)(void* actor);
using ActorIsInvisibleFn = bool (*)(void* actor);
using ActorGetOffhandSlotFn = const void* (*)(const void* actor);
using IsSolidBlockingBlockFn = bool (*)(void* region, const BlockPosI& pos);
using ItemStackBaseGetRawNameIdFn = std::string (*)(void* stack);
using NbtTreeFindFn = void* (*)(void* treeRoot, const NbtTreeKey* key);

using GetCarriedItemFn = void* (*)(void* player);
using GetItemUseDurationFn = int (*)(void* player);
using ItemGetMaxUseDurationFn = int (*)(const void* item, const void* stack);
using ItemGetDescriptionIdFn = const std::string& (*)(const void* item);

struct RttiItemFunctions {
    std::uintptr_t bowUse = 0;
    std::uintptr_t bowAnim = 0;
    std::uintptr_t crossbowUse = 0;
    std::uintptr_t crossbowAnim = 0;
    std::uintptr_t tridentUse = 0;
    std::uintptr_t enderPearlUse = 0;
    std::uintptr_t eggUse = 0;
    std::uintptr_t splashPotionUse = 0;
    std::uintptr_t lingeringPotionUse = 0;
    std::uintptr_t experienceBottleUse = 0;
    std::uintptr_t fishingRodUse = 0;
};

struct RuntimeSnapshot {
    bool valid = false;
    void* playerPtr = nullptr;
    void* blockSourcePtr = nullptr;
    Vec2 rotation{0.0f, 0.0f};
    hitbox::Track selfTrack{};
    Clock::time_point selfSampleTime{};
    Clock::time_point lastTick{};
    trajectory::ProjectileSpec spec{};
    std::vector<trajectory::TargetEntity> entities;
};

ProjectileTrajectoryModule* g_module = nullptr;

TessellatorBeginFn s_tessBegin = nullptr;
TessellatorColorFn s_tessColor = nullptr;
TessellatorVertexFn s_tessVertex = nullptr;
RenderMeshImmediatelyFn s_renderMesh = nullptr;
RenderLevelFn s_renderLevelOriginal = nullptr;
ServerPlayerNormalTickFn s_serverPlayerNormalTickOriginal = nullptr;
ServerPlayerDtorFn s_serverPlayerDtorOriginal = nullptr;
LevelDtorFn s_levelDtorOriginal = nullptr;
bool s_localWorldHooksInstalled = false;
trajectory::LocalWorldGate s_localWorldGate{};

FetchNearbyFn s_fetchNearby = nullptr;
ActorIsPlayerFn s_actorIsPlayer = nullptr;
ActorIsInvisibleFn s_actorIsInvisible = nullptr;
ActorGetOffhandSlotFn s_actorGetOffhandSlot = nullptr;
IsSolidBlockingBlockFn s_isSolidBlockingBlock = nullptr;
ItemStackBaseGetRawNameIdFn s_getRawNameId = nullptr;
NbtTreeFindFn s_nbtTreeFind = nullptr;

RttiItemFunctions s_rttiItems{};

std::uintptr_t s_renderMaterialGroup = 0;
MaterialPtr s_selectionMaterial;
MaterialPtr s_translucentMaterial;
MaterialPtr s_throughWallsMaterial;

std::mutex s_stateMutex;
RuntimeSnapshot s_snapshot{};

std::uintptr_t untagAddress(const void* ptr) noexcept {
    return reinterpret_cast<std::uintptr_t>(ptr) & kTbiAddressMask;
}

bool isValidPtr(const void* ptr) noexcept {
    // Strip ARM64 TBI / Android Scudo / MTE pointer tag bits [63:56].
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

std::uintptr_t resolveAdrp(std::uint32_t* instructions,
                           std::size_t count,
                           std::uint32_t targetRegister) {
    if (!instructions) return 0;
    for (std::size_t i = 0; i < count; ++i) {
        const std::uint32_t instruction = instructions[i];
        if ((instruction & 0x1F) != targetRegister) continue;

        if ((instruction & 0x9F000000) == 0x90000000) {
            const std::uint64_t immediateBits =
                ((static_cast<std::uint64_t>((instruction >> 3) & 0x1FFFFC)) |
                 (static_cast<std::uint64_t>((instruction >> 29) & 3))) << 43;
            const auto immediate = static_cast<std::int64_t>(immediateBits) >> 31;
            const std::uintptr_t page =
                (reinterpret_cast<std::uintptr_t>(&instructions[i]) & ~0xFFFULL) + immediate;

            for (std::size_t j = i + 1; j < count; ++j) {
                const std::uint32_t add = instructions[j];
                if ((add & 0xFF000000) == 0x91000000 &&
                    ((add >> 5) & 0x1F) == targetRegister &&
                    (add & 0x1F) == targetRegister) {
                    std::uint32_t immediate12 = (add >> 10) & 0xFFF;
                    if (add & 0x400000) immediate12 <<= 12;
                    return page + immediate12;
                }
                if ((add & 0x1F) == targetRegister) break;
            }
        }
        if ((instruction & 0x9F000000) == 0x10000000) {
            const std::uint64_t immediateBits =
                ((static_cast<std::uint64_t>((instruction >> 3) & 0x1FFFFC)) |
                 (static_cast<std::uint64_t>((instruction >> 29) & 3))) << 43;
            const auto immediate = static_cast<std::int64_t>(immediateBits) >> 43;
            return reinterpret_cast<std::uintptr_t>(&instructions[i]) + immediate;
        }
    }
    return 0;
}

MaterialPtr getMaterial(const char* name) {
    if (!s_renderMaterialGroup) return {};
    HashedString hashed(name);
    void** vtable = readVtable(reinterpret_cast<const void*>(s_renderMaterialGroup));
    if (!vtable || !isValidPtr(vtable[off::VTable::RenderMaterialGroup_getMaterial])) return {};
    using GetMaterialFn = MaterialPtr (*)(void*, const HashedString*);
    return reinterpret_cast<GetMaterialFn>(
        vtable[off::VTable::RenderMaterialGroup_getMaterial])(
        reinterpret_cast<void*>(s_renderMaterialGroup), &hashed);
}

void ensureMaterials() {
    if (!s_renderMaterialGroup) return;
    if (!s_selectionMaterial) s_selectionMaterial = getMaterial("selection_box");
    if (!s_translucentMaterial) s_translucentMaterial = getMaterial("name_tag_depth_tested");
    if (!s_throughWallsMaterial) {
        static constexpr const char* kCandidates[] = {
            "ui_fill_color",
            "ui_textured_and_glcolor",
        };
        for (const char* candidate : kCandidates) {
            s_throughWallsMaterial = getMaterial(candidate);
            if (s_throughWallsMaterial) break;
        }
    }
}

void* chooseMaterial(void* fallbackMaterial, bool throughWalls, float alpha) {
    if (throughWalls && s_throughWallsMaterial) {
        return &s_throughWallsMaterial;
    }
    if (alpha < 0.999f && s_translucentMaterial) {
        return &s_translucentMaterial;
    }
    if (s_selectionMaterial) {
        return &s_selectionMaterial;
    }
    if (s_translucentMaterial) {
        return &s_translucentMaterial;
    }
    return fallbackMaterial;
}

bool isActorRemoved(const void* actor) noexcept {
    std::uint8_t removed = 0;
    if (!readField(actor, off::Actor::mRemoved, removed)) return true;
    return removed != 0;
}

bool readActorBounds(const void* actor, AABB& outBox) noexcept {
    void* aabbComp = nullptr;
    constexpr std::size_t aabbCompOffset =
        off::Actor::mStateVectorComponent + off::BuiltInActorComponents::mAABBShapeComponent;
    if (!readField(actor, aabbCompOffset, aabbComp) || !isValidPtr(aabbComp)) return false;
    return readField(aabbComp, off::AABBShapeComponent::mAABB, outBox) &&
           trajectory::validBox(outBox);
}

bool readActorRotation(const void* actor, Vec2& outRot) noexcept {
    void* rotComp = nullptr;
    if (!readField(actor, off::Actor::mActorRotationComponent, rotComp) || !isValidPtr(rotComp)) {
        return false;
    }
    return readValue(rotComp, outRot) && trajectory::finiteVec2(outRot);
}

void* readActorLevel(const void* actor) noexcept {
    void* level = nullptr;
    if (!readField(actor, off::Actor::mLevel, level) || !isValidPtr(level)) {
        return nullptr;
    }
    return level;
}

void* readBlockSource(const void* actor) noexcept {
    void* dimension = nullptr;
    if (!readField(actor, off::Actor::mDimension, dimension) || !isValidPtr(dimension)) {
        return nullptr;
    }
    void* region = nullptr;
    if (!readField(dimension, off::Dimension::mBlockSource, region) || !isValidPtr(region)) {
        return nullptr;
    }
    return region;
}

bool querySolidBlock(const void* context, int x, int y, int z) {
    if (!isValidPtr(context) || !s_isSolidBlockingBlock) return false;
    const BlockPosI pos{x, y, z};
    return s_isSolidBlockingBlock(const_cast<void*>(context), pos);
}

void* readStackItem(void* stack) noexcept {
    if (!isValidPtr(stack)) return nullptr;
    void* counter = nullptr;
    if (!readField(stack, off::Inventory::ItemStackItemCounter, counter) || !isValidPtr(counter)) {
        return nullptr;
    }
    void* item = nullptr;
    if (!readValue(counter, item) || !isValidPtr(item)) return nullptr;
    return item;
}

bool matchRttiAddr(std::uintptr_t actual, std::uintptr_t expected) noexcept {
    return expected != 0 && actual == (expected & kTbiAddressMask);
}

trajectory::ProjectileKind identifyStackKind(void* stack) noexcept {
    if (!isValidPtr(stack)) return trajectory::ProjectileKind::None;

    std::uint8_t count = 0;
    if (!readField(stack, off::Inventory::ItemStackCount, count) || count == 0) {
        return trajectory::ProjectileKind::None;
    }

    void* item = readStackItem(stack);

    // Tier 1: Zero-allocation RTTI vtable comparison for the 9 C++ item classes
    // verified to have unique Item::use (slot 82) overrides on Bedrock 1.26.60.
    // Data-driven ComponentItem projectiles (snowball, wind_charge, blue_egg,
    // brown_egg) fall through to Tiers 2 and 3.
    if (item) {
        if (void* useFn = readVtableSlot(item, off::VTable::ItemUse)) {
            const std::uintptr_t addr = untagAddress(useFn);
            if (matchRttiAddr(addr, s_rttiItems.bowUse)) return trajectory::ProjectileKind::Bow;
            if (matchRttiAddr(addr, s_rttiItems.crossbowUse)) return trajectory::ProjectileKind::CrossbowArrow;
            if (matchRttiAddr(addr, s_rttiItems.tridentUse)) return trajectory::ProjectileKind::Trident;
            if (matchRttiAddr(addr, s_rttiItems.enderPearlUse)) return trajectory::ProjectileKind::EnderPearl;
            if (matchRttiAddr(addr, s_rttiItems.eggUse)) return trajectory::ProjectileKind::Egg;
            if (matchRttiAddr(addr, s_rttiItems.splashPotionUse)) return trajectory::ProjectileKind::SplashPotion;
            if (matchRttiAddr(addr, s_rttiItems.lingeringPotionUse)) return trajectory::ProjectileKind::LingeringPotion;
            if (matchRttiAddr(addr, s_rttiItems.experienceBottleUse)) return trajectory::ProjectileKind::ExperienceBottle;
            if (matchRttiAddr(addr, s_rttiItems.fishingRodUse)) return trajectory::ProjectileKind::FishingRod;
        }
        if (void* animFn = readVtableSlot(item, off::VTable::ItemGetAnimationFrameFor)) {
            const std::uintptr_t addr = untagAddress(animFn);
            if (matchRttiAddr(addr, s_rttiItems.bowAnim)) return trajectory::ProjectileKind::Bow;
            if (matchRttiAddr(addr, s_rttiItems.crossbowAnim)) return trajectory::ProjectileKind::CrossbowArrow;
        }
    }

    // Tier 2: ItemStackBase::getRawNameId (covers all vanilla & ComponentItem projectiles).
    if (s_getRawNameId) {
        try {
            const std::string rawName = s_getRawNameId(stack);
            const auto kind = trajectory::classifyItemName(rawName);
            if (kind != trajectory::ProjectileKind::None) return kind;
            if (!rawName.empty()) return trajectory::ProjectileKind::None;
        } catch (...) {
            // Fall through to Item::getDescriptionId.
        }
    }

    // Tier 3: Item::getDescriptionId (vtable slot 5: "item.bow", "item.wind_charge", ...).
    if (!item) return trajectory::ProjectileKind::None;
    void* descFn = readVtableSlot(item, off::Inventory::ItemGetDescriptionIdVtableIndex);
    if (!descFn) return trajectory::ProjectileKind::None;
    try {
        const std::string& descId = reinterpret_cast<ItemGetDescriptionIdFn>(descFn)(item);
        if (descId.size() <= 128) {
            return trajectory::classifyDescriptionId(descId);
        }
    } catch (...) {
        return trajectory::ProjectileKind::None;
    }
    return trajectory::ProjectileKind::None;
}

void* findNbtNode(void* compound, const char* keyName, std::size_t keyLen, std::uint32_t& outType) noexcept {
    outType = 0;
    if (!s_nbtTreeFind || !isValidPtr(compound)) return nullptr;
    auto* base = static_cast<std::byte*>(compound);
    const NbtTreeKey key{keyName, keyLen};
    void* node = s_nbtTreeFind(base + off::ShulkerPreview::CompoundTagTreeRoot, &key);
    if (!isValidPtr(node) || node == base + off::ShulkerPreview::CompoundTagTreeEnd) return nullptr;
    if (!readField(node, off::ShulkerPreview::NbtNodeType, outType)) return nullptr;
    return node;
}

// Inspects CompoundTag user data on Crossbow / Trident stacks for chargedItem
// (Arrow vs Firework Rocket) and enchantments (Multishot = 33, Riptide = 30).
void inspectStackNbt(void* stack, trajectory::HeldItemInfo& info) noexcept {
    if (!s_nbtTreeFind || !isValidPtr(stack)) return;
    void* compound = nullptr;
    if (!readField(stack, off::ShulkerPreview::ItemStackBaseUserData, compound) || !isValidPtr(compound)) {
        return;
    }

    // Crossbow "chargedItem" compound tag (Tag::Type::Compound == 10).
    if (info.baseKind == trajectory::ProjectileKind::CrossbowArrow ||
        info.baseKind == trajectory::ProjectileKind::CrossbowFirework) {
        std::uint32_t chargedType = 0;
        if (void* chargedNode = findNbtNode(compound, "chargedItem", 11, chargedType)) {
            if (chargedType == 10u) {
                auto* innerCompound = static_cast<std::byte*>(chargedNode) + off::ShulkerPreview::NbtNodePayload;
                bool hasAmmoCount = true;
                std::uint32_t countType = 0;
                if (void* countNode = findNbtNode(innerCompound, "Count", 5, countType)) {
                    if (countType == 1u) { // ByteTag
                        std::uint8_t byteCount = 0;
                        if (readField(countNode, off::ShulkerPreview::NbtNodeNumericValue, byteCount)) {
                            hasAmmoCount = byteCount > 0;
                        }
                    }
                }
                if (hasAmmoCount) {
                    info.crossbowCharged = true;
                    std::uint32_t nameType = 0;
                    if (void* nameNode = findNbtNode(innerCompound, "Name", 4, nameType)) {
                        if (nameType == 8u) { // Tag::Type::String
                            try {
                                const auto* strPtr = reinterpret_cast<const std::string*>(
                                    static_cast<const std::byte*>(nameNode) + off::ShulkerPreview::NbtNodeNumericValue);
                                if (strPtr->size() <= 128) {
                                    const std::string lower = trajectory::toLowerAscii(*strPtr);
                                    if (lower.find("firework_rocket") != std::string::npos) {
                                        info.crossbowLoadedFirework = true;
                                    }
                                }
                            } catch (...) {
                                // Leave as arrow on unreadable string.
                            }
                        }
                    }
                }
            }
        }
    }

    // Enchantment list "ench" (Tag::Type::List == 9; entries are CompoundTag* with ShortTag "id").
    if (info.baseKind == trajectory::ProjectileKind::CrossbowArrow ||
        info.baseKind == trajectory::ProjectileKind::CrossbowFirework ||
        info.baseKind == trajectory::ProjectileKind::Trident) {
        std::uint32_t enchType = 0;
        void* enchNode = findNbtNode(compound, "ench", 4, enchType);
        if (!enchNode || enchType != 9u) return;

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
            if (!idNode || (idType != 2u && idType != 3u)) continue; // ShortTag or IntTag
            int enchantId = 0;
            if (idType == 2u) {
                std::int16_t shortId = 0;
                if (!readField(idNode, off::ShulkerPreview::NbtNodeNumericValue, shortId)) continue;
                enchantId = static_cast<int>(shortId);
            } else {
                std::int32_t intId = 0;
                if (!readField(idNode, off::ShulkerPreview::NbtNodeNumericValue, intId)) continue;
                enchantId = static_cast<int>(intId);
            }
            if (enchantId == trajectory::kEnchantMultishot) info.hasMultishot = true;
            if (enchantId == trajectory::kEnchantRiptide) info.hasRiptide = true;
        }
    }
}

trajectory::HeldItemInfo inspectHeldProjectile(void* localPlayer, bool checkOffhand) noexcept {
    trajectory::HeldItemInfo info{};
    if (!isValidPtr(localPlayer) || isActorRemoved(localPlayer)) return info;

    void* activeStack = nullptr;
    if (void* carriedFn = readVtableSlot(localPlayer, off::VTable::PlayerGetCarriedItem)) {
        void* mainStack = reinterpret_cast<GetCarriedItemFn>(carriedFn)(localPlayer);
        const auto kind = identifyStackKind(mainStack);
        if (kind != trajectory::ProjectileKind::None) {
            info.baseKind = kind;
            info.fromOffhand = false;
            activeStack = mainStack;
        }
    }

    if (!activeStack && checkOffhand && s_actorGetOffhandSlot) {
        void* offStack = const_cast<void*>(s_actorGetOffhandSlot(localPlayer));
        const auto kind = identifyStackKind(offStack);
        if (kind != trajectory::ProjectileKind::None) {
            info.baseKind = kind;
            info.fromOffhand = true;
            activeStack = offStack;
        }
    }

    if (!activeStack) return info;

    // Check active use/draw duration (only applies to mainhand chargeable items).
    if (!info.fromOffhand &&
        (info.baseKind == trajectory::ProjectileKind::Bow ||
         info.baseKind == trajectory::ProjectileKind::CrossbowArrow ||
         info.baseKind == trajectory::ProjectileKind::CrossbowFirework ||
         info.baseKind == trajectory::ProjectileKind::Trident)) {
        if (void* useDurFn = readVtableSlot(localPlayer, off::VTable::PlayerGetItemUseDuration)) {
            const int remaining = reinterpret_cast<GetItemUseDurationFn>(useDurFn)(localPlayer);
            if (remaining > 0) {
                info.isDrawing = true;
                int maxUse = trajectory::kBowDefaultMaxUseTicks;
                if (void* item = readStackItem(activeStack)) {
                    if (void* maxUseFn = readVtableSlot(item, off::VTable::ItemGetMaxUseDuration)) {
                        const int queried = reinterpret_cast<ItemGetMaxUseDurationFn>(maxUseFn)(item, activeStack);
                        if (queried > 0 && queried <= 720000) maxUse = queried;
                    }
                }
                info.drawTicks = std::max(0, maxUse - remaining);
            }
        }
    }

    inspectStackNbt(activeStack, info);
    return info;
}

void clearSnapshot() {
    std::lock_guard lock(s_stateMutex);
    s_snapshot.valid = false;
    s_snapshot.playerPtr = nullptr;
    s_snapshot.blockSourcePtr = nullptr;
    s_snapshot.spec = {};
    s_snapshot.entities.clear();
    s_snapshot.selfTrack = {};
    s_snapshot.lastTick = {};
}

void updateSnapshot(void* localPlayer) {
    if (!g_module || !isValidPtr(localPlayer) || isActorRemoved(localPlayer)) {
        clearSnapshot();
        return;
    }

    // Track local-world status even when disabled so toggling the module on
    // mid-session immediately reflects whether we are in singleplayer or on a
    // remote multiplayer server.
    const bool inLocalWorld = s_localWorldGate.onLocalPlayerTick(readActorLevel(localPlayer));
    if (!inLocalWorld || !g_module->enabled) {
        clearSnapshot();
        return;
    }

    const auto cfg = g_module->snapshotConfig();
    const trajectory::ProjectileFilterConfig filter{
        cfg.showBowsAndCrossbows,
        cfg.showTridents,
        cfg.showThrowables,
        cfg.showFishingRod,
        cfg.onlyWhenAiming,
    };

    const trajectory::HeldItemInfo held = inspectHeldProjectile(localPlayer, cfg.checkOffhand);
    const trajectory::ProjectileSpec spec = trajectory::buildProjectileSpec(held, filter);
    if (!spec.valid) {
        clearSnapshot();
        return;
    }

    AABB playerBox{};
    Vec2 playerRot{};
    if (!readActorBounds(localPlayer, playerBox) || !readActorRotation(localPlayer, playerRot)) {
        clearSnapshot();
        return;
    }

    const Vec3 eyePos = trajectory::eyePositionFromBox(playerBox);
    void* blockSource = readBlockSource(localPlayer);

    std::vector<trajectory::TargetEntity> entities;
    if (s_fetchNearby) {
        Vec3 extent{kEntityScanRadius, kEntityScanRadius, kEntityScanRadius};
        const ActorVec actors = s_fetchNearby(localPlayer, &extent, 1);
        if (isValidPtr(actors.begin) && actors.end > actors.begin) {
            const std::size_t count = std::min(
                static_cast<std::size_t>(actors.end - actors.begin), kMaxScannedEntities);
            entities.reserve(count);
            for (std::size_t i = 0; i < count; ++i) {
                void* actor = actors.begin[i].mActor;
                if (!isValidPtr(actor) || actor == localPlayer || isActorRemoved(actor)) continue;

                std::uint32_t categories = 0;
                if (!readField(actor, off::Actor::mCategories, categories)) continue;
                const bool categoryPlayer = (categories & off::ActorCategories::IsPlayer) != 0;
                const bool nativePlayer = s_actorIsPlayer && s_actorIsPlayer(actor);
                const bool isPlayer = categoryPlayer || nativePlayer;
                const bool isMob = (categories & off::ActorCategories::IsMob) != 0;
                if (!isPlayer && !isMob) continue;

                if (s_actorIsInvisible && s_actorIsInvisible(actor)) continue;

                AABB box{};
                if (!readActorBounds(actor, box)) continue;
                entities.push_back(trajectory::TargetEntity{actor, box, isPlayer});
            }
        }
    }

    const auto now = Clock::now();
    std::lock_guard lock(s_stateMutex);
    if (s_snapshot.playerPtr != localPlayer) {
        s_snapshot.selfTrack = {};
        s_snapshot.selfSampleTime = now;
    }
    const float elapsed = (s_snapshot.selfSampleTime.time_since_epoch().count() != 0)
        ? std::chrono::duration<float>(now - s_snapshot.selfSampleTime).count()
        : 0.05f;
    if (hitbox::pushSample(s_snapshot.selfTrack, eyePos, elapsed)) {
        s_snapshot.selfSampleTime = now;
    }
    s_snapshot.valid = true;
    s_snapshot.playerPtr = localPlayer;
    s_snapshot.blockSourcePtr = blockSource;
    s_snapshot.rotation = playerRot;
    s_snapshot.spec = spec;
    s_snapshot.entities = std::move(entities);
    s_snapshot.lastTick = now;
}

void setTessColor(void* tessellator, std::uint32_t rgb, float alpha) {
    s_tessColor(tessellator,
                static_cast<float>((rgb >> 16) & 0xFF) / 255.0f,
                static_cast<float>((rgb >> 8) & 0xFF) / 255.0f,
                static_cast<float>(rgb & 0xFF) / 255.0f,
                std::clamp(alpha, 0.0f, 1.0f));
}

void flushMesh(void* screenContext, void* tessellator, void* material) {
    char pad[0x58]{};
    s_renderMesh(screenContext, tessellator, material, pad);
}

void drawSegments(void* screenContext,
                  void* tessellator,
                  void* material,
                  const std::vector<std::pair<Vec3, Vec3>>& segments,
                  const Vec3& camera,
                  std::uint32_t rgb,
                  float alpha,
                  float thickness,
                  bool closeJoints) {
    if (segments.empty() || alpha <= 0.001f || !material) return;

    const float safeThickness = std::clamp(thickness, trajectory::kMinLineThickness, trajectory::kMaxLineThickness);
    const bool thick = safeThickness > 1.05f;

    if (thick) {
        const float halfWidth = safeThickness * 0.0055f;
        std::vector<Vec3> joints;
        if (closeJoints) joints = thicklines::collectJoints(segments);

        s_tessBegin(tessellator, nullptr, 1,
                    thicklines::thickVertexCount(segments.size(), joints.size()), 0);
        setTessColor(tessellator, rgb, alpha);

        auto emit = [&tessellator](const Vec3& v) {
            s_tessVertex(tessellator, v.x, v.y, v.z);
        };
        for (const auto& [from, to] : segments) {
            thicklines::emitSegment(from, to, camera, halfWidth, emit);
        }
        for (const Vec3& joint : joints) {
            thicklines::emitJointDot(joint, camera, halfWidth, emit);
        }
        flushMesh(screenContext, tessellator, material);
        return;
    }

    s_tessBegin(tessellator, nullptr, 4, static_cast<int>(segments.size() * 2), 0);
    setTessColor(tessellator, rgb, alpha);
    for (const auto& [from, to] : segments) {
        s_tessVertex(tessellator, from.x - camera.x, from.y - camera.y, from.z - camera.z);
        s_tessVertex(tessellator, to.x - camera.x, to.y - camera.y, to.z - camera.z);
    }
    flushMesh(screenContext, tessellator, material);
}

void drawDots(void* screenContext,
              void* tessellator,
              void* material,
              const std::vector<Vec3>& dots,
              const Vec3& camera,
              std::uint32_t rgb,
              float alpha,
              float thickness) {
    if (dots.empty() || alpha <= 0.001f || !material) return;

    const float safeThickness = std::clamp(thickness, trajectory::kMinLineThickness, trajectory::kMaxLineThickness);
    const float radius = std::max(0.014f, safeThickness * 0.0085f);

    s_tessBegin(tessellator, nullptr, 1, static_cast<int>(dots.size() * 8), 0);
    setTessColor(tessellator, rgb, alpha);
    auto emit = [&tessellator](const Vec3& v) {
        s_tessVertex(tessellator, v.x, v.y, v.z);
    };
    for (const Vec3& pt : dots) {
        thicklines::emitJointDot(pt, camera, radius, emit);
    }
    flushMesh(screenContext, tessellator, material);
}

void emitDoubleSidedFace(void* tessellator, const blockoutline::Face& face, const Vec3& camera) {
    for (int i = 0; i < 4; ++i) {
        s_tessVertex(tessellator, face[i].x - camera.x, face[i].y - camera.y, face[i].z - camera.z);
    }
    for (int i = 3; i >= 0; --i) {
        s_tessVertex(tessellator, face[i].x - camera.x, face[i].y - camera.y, face[i].z - camera.z);
    }
}

void drawBoxHighlight(void* screenContext,
                      void* tessellator,
                      void* fallbackMaterial,
                      const blockoutline::Box& box,
                      int faceOnly,
                      const Vec3& camera,
                      std::uint32_t rgb,
                      float fillAlpha,
                      float outlineThickness,
                      bool throughWalls) {
    // 1. Translucent fill (impacted face for blocks, all 6 faces for entities).
    if (fillAlpha > 0.001f) {
        void* fillMat = chooseMaterial(fallbackMaterial, throughWalls, fillAlpha);
        if (fillMat) {
            if (blockoutline::validFacing(faceOnly)) {
                const blockoutline::Face face = blockoutline::boxFace(box, faceOnly);
                s_tessBegin(tessellator, nullptr, 1, 8, 0);
                setTessColor(tessellator, rgb, fillAlpha);
                emitDoubleSidedFace(tessellator, face, camera);
                flushMesh(screenContext, tessellator, fillMat);
            } else {
                const auto faces = blockoutline::boxFaces(box);
                s_tessBegin(tessellator, nullptr, 1, static_cast<int>(faces.size() * 8), 0);
                setTessColor(tessellator, rgb, fillAlpha);
                for (const auto& face : faces) {
                    emitDoubleSidedFace(tessellator, face, camera);
                }
                flushMesh(screenContext, tessellator, fillMat);
            }
        }
    }

    // 2. Crisp outline edges around the target box.
    const float outlineAlpha = std::clamp(fillAlpha + 0.55f, 0.35f, 1.0f);
    void* outlineMat = chooseMaterial(fallbackMaterial, throughWalls, outlineAlpha);
    if (!outlineMat) return;
    const auto edges = blockoutline::boxEdges(box);
    std::vector<std::pair<Vec3, Vec3>> segs;
    segs.reserve(edges.size());
    for (const auto& edge : edges) {
        segs.emplace_back(edge.from, edge.to);
    }
    drawSegments(screenContext, tessellator, outlineMat, segs, camera, rgb,
                 outlineAlpha, std::min(outlineThickness, 4.0f), true);
}

void renderTrajectory(void* levelRenderer, void* screenContext) {
    if (!g_module || !g_module->enabled) return;
    if (!s_localWorldGate.isAllowed()) return;
    if (!isValidPtr(levelRenderer) || !isValidPtr(screenContext)) return;
    if (!s_tessBegin || !s_tessColor || !s_tessVertex || !s_renderMesh) return;

    const auto now = Clock::now();
    RuntimeSnapshot snap{};
    {
        std::lock_guard lock(s_stateMutex);
        if (!s_snapshot.valid || s_snapshot.lastTick.time_since_epoch().count() == 0 ||
            now - s_snapshot.lastTick > kSnapshotMaxAge) {
            return;
        }
        snap = s_snapshot;
    }

    void* tessellator = nullptr;
    if (!readField(screenContext, off::ScreenContext::mTessellator, tessellator) || !isValidPtr(tessellator)) {
        return;
    }

    void* playerRenderer = nullptr;
    if (!readField(levelRenderer, off::LevelRenderer::mLevelRendererPlayer, playerRenderer) ||
        !isValidPtr(playerRenderer)) {
        return;
    }

    Vec3 camera{};
    if (!readField(playerRenderer, off::LevelRendererPlayer::mCamPos, camera) ||
        !trajectory::finiteVec3(camera)) {
        return;
    }

    // Read live camera rotation & block source from the local player for silky
    // 60-120 FPS aim updates and portal/dimension-change safety.
    if (!isValidPtr(snap.playerPtr) || isActorRemoved(snap.playerPtr)) {
        return;
    }
    Vec2 liveRot = snap.rotation;
    if (Vec2 queriedRot{}; readActorRotation(snap.playerPtr, queriedRot)) {
        liveRot = queriedRot;
    }
    void* liveBlockSource = readBlockSource(snap.playerPtr);
    if (!isValidPtr(liveBlockSource)) {
        liveBlockSource = snap.blockSourcePtr;
    }

    // Smoothly interpolate player eye position between ticks.
    Vec3 smoothEye = snap.selfTrack.curCenter;
    if (snap.selfTrack.hasPrev) {
        const float dtSample = std::chrono::duration<float>(now - snap.selfSampleTime).count();
        const float frac = hitbox::sampleFraction(dtSample, snap.selfTrack.intervalSeconds);
        const Vec3 offset = hitbox::sampleOffset(snap.selfTrack.prevCenter, snap.selfTrack.curCenter, frac);
        smoothEye.x += offset.x;
        smoothEye.y += offset.y;
        smoothEye.z += offset.z;
    }
    const Vec3 spawnOrigin = trajectory::projectileSpawnOrigin(smoothEye, snap.spec.spawnOffsetY);

    const float subTickSeconds = std::chrono::duration<float>(now - snap.lastTick).count();
    const float speedOverride = trajectory::effectiveInitialSpeed(snap.spec, subTickSeconds);

    const trajectory::SolidBlockQuery blockQuery{
        liveBlockSource,
        (isValidPtr(liveBlockSource) && s_isSolidBlockingBlock) ? &querySolidBlock : nullptr,
    };

    const auto cfg = g_module->snapshotConfig();

    std::array<trajectory::TrajectoryResult, 3> arcs{};
    const int shotCount = std::clamp(snap.spec.shotCount, 1, 3);
    int visibleArcs = 0;
    for (int i = 0; i < shotCount; ++i) {
        arcs[static_cast<std::size_t>(i)] = trajectory::simulateTrajectory(
            snap.spec, spawnOrigin, liveRot,
            snap.spec.yawSpreadDeg[static_cast<std::size_t>(i)],
            speedOverride, blockQuery, snap.entities);
        const auto& arc = arcs[static_cast<std::size_t>(i)];
        if (arc.points.size() >= 2 &&
            (!cfg.onlyOnEntityHit || arc.hitKind == trajectory::HitKind::Entity)) {
            ++visibleArcs;
        }
    }
    if (visibleArcs == 0) return;

    ensureMaterials();
    void* fallbackMaterial = static_cast<std::byte*>(playerRenderer) +
                             off::LevelRendererPlayer::mSelectionOverlayMaterial;

    bedrocktools::core::ScopedShaderColor shaderColor(screenContext);
    if (!shaderColor) return;

    const double seconds = std::chrono::duration<double>(now.time_since_epoch()).count();
    const std::uint32_t baseLineRgb = blockoutline::animatedRgb(
        cfg.lineColor, cfg.rainbow, seconds, cfg.rainbowSpeed);
    const std::uint32_t entityLineRgb = cfg.rainbow
        ? baseLineRgb
        : (cfg.entityHitColor & 0x00FFFFFFu);
    const std::uint32_t blockHighlightRgb = blockoutline::animatedRgb(
        cfg.blockHighlightColor, cfg.rainbow, seconds, cfg.rainbowSpeed);
    const std::uint32_t entityHighlightRgb = cfg.rainbow
        ? baseLineRgb
        : (cfg.entityHighlightColor & 0x00FFFFFFu);

    const float lineAlpha = std::clamp(cfg.lineOpacity, 0.0f, 1.0f);
    void* lineMat = chooseMaterial(fallbackMaterial, cfg.throughWalls, lineAlpha);

    // Avoid highlighting the exact same block or entity twice on Multishot shots.
    std::vector<BlockPos> highlightedBlocks;
    std::vector<const void*> highlightedEntities;

    for (int i = 0; i < shotCount; ++i) {
        const auto& arc = arcs[static_cast<std::size_t>(i)];
        if (arc.points.size() < 2) continue;
        if (cfg.onlyOnEntityHit && arc.hitKind != trajectory::HitKind::Entity) continue;

        const bool hitEntity = arc.hitKind == trajectory::HitKind::Entity;
        const std::uint32_t arcRgb = hitEntity ? entityLineRgb : baseLineRgb;
        const std::vector<Vec3> visualPoints = trajectory::applyHandStartBlend(
            arc.points, liveRot, snap.spec.fromOffhand);

        // 1. Trajectory line / dashes / dots.
        if (lineMat && lineAlpha > 0.001f) {
            switch (trajectory::safeLineStyle(cfg.lineStyle)) {
                case trajectory::StyleDashed: {
                    const auto dashes = trajectory::buildDashedSegments(visualPoints);
                    drawSegments(screenContext, tessellator, lineMat, dashes, camera,
                                 arcRgb, lineAlpha, cfg.lineThickness, false);
                    break;
                }
                case trajectory::StyleDotted: {
                    const auto dots = trajectory::buildDottedPoints(visualPoints);
                    drawDots(screenContext, tessellator, lineMat, dots, camera,
                             arcRgb, lineAlpha, cfg.lineThickness);
                    break;
                }
                case trajectory::StyleSolid:
                default: {
                    const auto segs = trajectory::buildSolidSegments(visualPoints);
                    drawSegments(screenContext, tessellator, lineMat, segs, camera,
                                 arcRgb, lineAlpha, cfg.lineThickness, true);
                    break;
                }
            }
        }

        // 2. Impact reticle / surface-aligned ring marker.
        if (cfg.impactMarker && arc.hitKind != trajectory::HitKind::None && lineMat && lineAlpha > 0.001f) {
            const auto markerSegs = (arc.hitKind == trajectory::HitKind::Block)
                ? trajectory::buildBlockImpactMarker(arc.hitPos, arc.hitFace)
                : trajectory::buildEntityImpactMarker(arc.hitPos, camera);
            drawSegments(screenContext, tessellator, lineMat, markerSegs, camera,
                         arcRgb, lineAlpha, std::min(cfg.lineThickness, 4.5f), true);
        }

        // 3. Target block highlight (face fill + full block outline).
        if (cfg.blockHighlight && arc.hitKind == trajectory::HitKind::Block) {
            bool seen = false;
            for (const BlockPos& prev : highlightedBlocks) {
                if (prev.x == arc.hitBlock.x && prev.y == arc.hitBlock.y && prev.z == arc.hitBlock.z) {
                    seen = true;
                    break;
                }
            }
            if (!seen) {
                highlightedBlocks.push_back(arc.hitBlock);
                const blockoutline::Box box = blockoutline::makeBlockBox(arc.hitBlock, 0.004f);
                drawBoxHighlight(screenContext, tessellator, fallbackMaterial,
                                 box, arc.hitFace, camera, blockHighlightRgb,
                                 cfg.blockHighlightOpacity, cfg.lineThickness, cfg.throughWalls);
            }
        }

        // 4. Target entity bounding-box highlight (6-face fill + outline).
        if (cfg.entityHighlight && arc.hitKind == trajectory::HitKind::Entity &&
            trajectory::validBox(arc.hitEntityBox)) {
            bool seen = false;
            for (const void* prev : highlightedEntities) {
                if (prev != nullptr && prev == arc.hitActor) {
                    seen = true;
                    break;
                }
            }
            if (!seen) {
                highlightedEntities.push_back(arc.hitActor);
                constexpr float kEntityExpand = 0.012f;
                const blockoutline::Box box{
                    {arc.hitEntityBox.min.x - kEntityExpand,
                     arc.hitEntityBox.min.y - kEntityExpand,
                     arc.hitEntityBox.min.z - kEntityExpand},
                    {arc.hitEntityBox.max.x + kEntityExpand,
                     arc.hitEntityBox.max.y + kEntityExpand,
                     arc.hitEntityBox.max.z + kEntityExpand},
                };
                drawBoxHighlight(screenContext, tessellator, fallbackMaterial,
                                 box, -1, camera, entityHighlightRgb,
                                 cfg.entityHighlightOpacity, cfg.lineThickness, cfg.throughWalls);
            }
        }
    }
}

void renderLevelHook(void* levelRenderer, void* screenContext, void* a3) {
    if (s_renderLevelOriginal) {
        s_renderLevelOriginal(levelRenderer, screenContext, a3);
    }
    renderTrajectory(levelRenderer, screenContext);
}

void serverPlayerNormalTickHook(void* serverPlayer) {
    s_localWorldGate.onServerPlayerTick(serverPlayer);
    if (s_serverPlayerNormalTickOriginal) {
        s_serverPlayerNormalTickOriginal(serverPlayer);
    }
}

void* serverPlayerDtorHook(void* serverPlayer) {
    if (s_localWorldGate.onServerPlayerDestroyed(serverPlayer)) {
        clearSnapshot();
    }
    return s_serverPlayerDtorOriginal ? s_serverPlayerDtorOriginal(serverPlayer) : nullptr;
}

void* levelDtorHook(void* level) {
    s_localWorldGate.onLevelDestroyed();
    clearSnapshot();
    return s_levelDtorOriginal ? s_levelDtorOriginal(level) : nullptr;
}

void installLocalWorldHooks() {
    if (s_localWorldHooksInstalled) return;
    s_localWorldHooksInstalled = true;

    if (const std::uintptr_t fn =
            bedrocktools::memory::resolve(bedrocktools::memory::SignatureId::ServerPlayerNormalTick)) {
        bedrocktools::hooks::install(
            reinterpret_cast<void*>(fn),
            reinterpret_cast<void*>(&serverPlayerNormalTickHook),
            reinterpret_cast<void**>(&s_serverPlayerNormalTickOriginal));
    }
    if (const std::uintptr_t fn =
            bedrocktools::memory::resolve(bedrocktools::memory::SignatureId::ServerPlayerDtor)) {
        bedrocktools::hooks::install(
            reinterpret_cast<void*>(fn),
            reinterpret_cast<void*>(&serverPlayerDtorHook),
            reinterpret_cast<void**>(&s_serverPlayerDtorOriginal));
    }
    if (const std::uintptr_t fn =
            bedrocktools::memory::resolve(bedrocktools::memory::SignatureId::LevelDtor)) {
        bedrocktools::hooks::install(
            reinterpret_cast<void*>(fn),
            reinterpret_cast<void*>(&levelDtorHook),
            reinterpret_cast<void**>(&s_levelDtorOriginal));
    }
}

void resolveNativeFunctions() {
    auto resolve = [](bedrocktools::memory::SignatureId id) -> std::uintptr_t {
        return bedrocktools::memory::resolve(id);
    };

    if (const std::uintptr_t fn = resolve(bedrocktools::memory::SignatureId::TessellatorBegin)) {
        s_tessBegin = reinterpret_cast<TessellatorBeginFn>(fn);
    }
    if (const std::uintptr_t fn = resolve(bedrocktools::memory::SignatureId::TessellatorColor)) {
        s_tessColor = reinterpret_cast<TessellatorColorFn>(fn);
    }
    if (const std::uintptr_t fn = resolve(bedrocktools::memory::SignatureId::TessellatorVertex)) {
        s_tessVertex = reinterpret_cast<TessellatorVertexFn>(fn);
    }

    std::uintptr_t renderMesh = resolve(bedrocktools::memory::SignatureId::MeshHelpersRenderMeshImmediately2);
    if (!renderMesh) {
        renderMesh = resolve(bedrocktools::memory::SignatureId::MeshHelpersRenderMeshImmediately);
    }
    if (renderMesh) s_renderMesh = reinterpret_cast<RenderMeshImmediatelyFn>(renderMesh);

    if (const std::uintptr_t matGroup = resolve(bedrocktools::memory::SignatureId::RenderMaterialGroupCommon)) {
        const std::uintptr_t addr = resolveAdrp(reinterpret_cast<std::uint32_t*>(matGroup), 2, 0);
        if (addr) {
            s_renderMaterialGroup = addr + off::MaterialGroup::mRenderMaterialGroupOffset;
        }
    }

    s_fetchNearby = reinterpret_cast<FetchNearbyFn>(
        resolve(bedrocktools::memory::SignatureId::ActorFetchNearbyActorsSorted));
    s_actorIsPlayer = reinterpret_cast<ActorIsPlayerFn>(
        resolve(bedrocktools::memory::SignatureId::ActorIsPlayer));
    s_actorIsInvisible = reinterpret_cast<ActorIsInvisibleFn>(
        resolve(bedrocktools::memory::SignatureId::ActorIsInvisible));
    s_actorGetOffhandSlot = reinterpret_cast<ActorGetOffhandSlotFn>(
        resolve(bedrocktools::memory::SignatureId::ActorGetOffhandSlot));
    s_isSolidBlockingBlock = reinterpret_cast<IsSolidBlockingBlockFn>(
        resolve(bedrocktools::memory::SignatureId::BlockSourceIsSolidBlockingBlock));
    s_getRawNameId = reinterpret_cast<ItemStackBaseGetRawNameIdFn>(
        resolve(bedrocktools::memory::SignatureId::ItemStackBaseGetRawNameId));
    s_nbtTreeFind = reinterpret_cast<NbtTreeFindFn>(
        resolve(bedrocktools::memory::SignatureId::NbtTreeFind));

    s_rttiItems.bowUse = pl::memory::resolveVtableFunction("7BowItem", off::VTable::ItemUse, kMinecraftLibrary);
    s_rttiItems.bowAnim = pl::memory::resolveVtableFunction("7BowItem", off::VTable::ItemGetAnimationFrameFor, kMinecraftLibrary);
    s_rttiItems.crossbowUse = pl::memory::resolveVtableFunction("12CrossbowItem", off::VTable::ItemUse, kMinecraftLibrary);
    s_rttiItems.crossbowAnim = pl::memory::resolveVtableFunction("12CrossbowItem", off::VTable::ItemGetAnimationFrameFor, kMinecraftLibrary);
    s_rttiItems.tridentUse = pl::memory::resolveVtableFunction("11TridentItem", off::VTable::ItemUse, kMinecraftLibrary);
    s_rttiItems.enderPearlUse = pl::memory::resolveVtableFunction("14EnderpearlItem", off::VTable::ItemUse, kMinecraftLibrary);
    s_rttiItems.eggUse = pl::memory::resolveVtableFunction("7EggItem", off::VTable::ItemUse, kMinecraftLibrary);
    s_rttiItems.splashPotionUse = pl::memory::resolveVtableFunction("16SplashPotionItem", off::VTable::ItemUse, kMinecraftLibrary);
    s_rttiItems.lingeringPotionUse = pl::memory::resolveVtableFunction("19LingeringPotionItem", off::VTable::ItemUse, kMinecraftLibrary);
    s_rttiItems.experienceBottleUse = pl::memory::resolveVtableFunction("20ExperiencePotionItem", off::VTable::ItemUse, kMinecraftLibrary);
    s_rttiItems.fishingRodUse = pl::memory::resolveVtableFunction("14FishingRodItem", off::VTable::ItemUse, kMinecraftLibrary);
}

template <typename T>
bool readFirst(const nlohmann::json& j, std::initializer_list<const char*> keys, T& target) {
    for (const char* key : keys) {
        if (!j.contains(key)) continue;
        try {
            if constexpr (std::is_same_v<T, bool>) {
                if (j[key].is_boolean()) {
                    target = j[key].get<bool>();
                    return true;
                }
            } else if constexpr (std::is_floating_point_v<T>) {
                if (!j[key].is_boolean() && !j[key].is_string()) {
                    target = j[key].get<T>();
                    return true;
                }
            } else if constexpr (std::is_integral_v<T>) {
                if (j[key].is_number_integer()) {
                    target = j[key].get<T>();
                    return true;
                }
            }
        } catch (...) {
        }
    }
    return false;
}

void readColor(const nlohmann::json& j, std::initializer_list<const char*> keys, std::uint32_t& target) {
    for (const char* key : keys) {
        if (!j.contains(key)) continue;
        try {
            if (j[key].is_string()) {
                std::uint32_t parsed = 0;
                if (trajectory::parseColorHex(j[key].get<std::string>(), parsed)) {
                    target = parsed;
                    return;
                }
            } else if (j[key].is_number_integer()) {
                target = 0xFF000000u | (static_cast<std::uint32_t>(j[key].get<std::int64_t>()) & 0x00FFFFFFu);
                return;
            }
        } catch (...) {
        }
    }
}

void readLineStyle(const nlohmann::json& j, int& target) {
    if (!j.contains("lineStyle")) return;
    try {
        if (j["lineStyle"].is_string()) {
            target = trajectory::parseLineStyleRadio(j["lineStyle"].get<std::string>(), target);
        } else if (j["lineStyle"].is_number_integer()) {
            target = trajectory::safeLineStyle(j["lineStyle"].get<int>());
        }
    } catch (...) {
    }
}

} // namespace

ProjectileTrajectoryModule::ProjectileTrajectoryModule()
    : Module("Trajectory Preview",
             "Previews 3D landing arcs and impact targets in singleplayer worlds (disabled on servers).") {
    showInMenu = true;
    hideInHudEditor = true;
    g_module = this;
}

ProjectileTrajectoryModule::~ProjectileTrajectoryModule() {
    if (g_module == this) g_module = nullptr;
    clearSnapshot();
}

void ProjectileTrajectoryModule::onInit() {
    const std::uintptr_t renderLevel =
        bedrocktools::memory::resolve(bedrocktools::memory::SignatureId::RenderLevel);
    if (renderLevel) m_patchTarget = reinterpret_cast<void*>(renderLevel);

    resolveNativeFunctions();
    installLocalWorldHooks();

    bedrocktools::events::bus().subscribe<bedrocktools::events::LocalPlayerTickEvent>(
        [this](auto& event) {
            if (g_module == this) updateSnapshot(event.player);
        });
    bedrocktools::events::bus().subscribe<bedrocktools::events::ScreenStateEvent>(
        [this](const auto& event) {
            if (g_module == this && event.phase == bedrocktools::events::ScreenPhase::Opened) {
                clearSnapshot();
            }
        });
}

void ProjectileTrajectoryModule::applyPatch() {
    if (m_patched || !m_patchTarget) return;
    const auto handle = bedrocktools::hooks::install(
        m_patchTarget,
        reinterpret_cast<void*>(&renderLevelHook),
        reinterpret_cast<void**>(&s_renderLevelOriginal));
    m_patched = handle != nullptr;
}

void ProjectileTrajectoryModule::onEnable() {
    applyPatch();
}

void ProjectileTrajectoryModule::onDisable() {
    clearSnapshot();
}

ProjectileTrajectoryModule::ConfigSnapshot ProjectileTrajectoryModule::snapshotConfig() const {
    std::lock_guard lock(m_configMutex);
    ConfigSnapshot snap{};
    snap.lineStyle = trajectory::safeLineStyle(lineStyle);
    snap.lineColor = 0xFF000000u | (lineColor & 0x00FFFFFFu);
    snap.entityHitColor = 0xFF000000u | (entityHitColor & 0x00FFFFFFu);
    snap.lineOpacity = std::clamp(lineOpacity, 0.0f, 1.0f);
    snap.lineThickness = std::clamp(lineThickness, trajectory::kMinLineThickness, trajectory::kMaxLineThickness);
    snap.rainbow = rainbow;
    snap.rainbowSpeed = std::clamp(rainbowSpeed, 0.05f, 1.0f);

    snap.impactMarker = impactMarker;
    snap.blockHighlight = blockHighlight;
    snap.blockHighlightColor = 0xFF000000u | (blockHighlightColor & 0x00FFFFFFu);
    snap.blockHighlightOpacity = std::clamp(blockHighlightOpacity, 0.0f, 1.0f);

    snap.entityHighlight = entityHighlight;
    snap.entityHighlightColor = 0xFF000000u | (entityHighlightColor & 0x00FFFFFFu);
    snap.entityHighlightOpacity = std::clamp(entityHighlightOpacity, 0.0f, 1.0f);

    snap.onlyWhenAiming = onlyWhenAiming;
    snap.onlyOnEntityHit = onlyOnEntityHit;
    snap.showBowsAndCrossbows = showBowsAndCrossbows;
    snap.showTridents = showTridents;
    snap.showThrowables = showThrowables;
    snap.showFishingRod = showFishingRod;
    snap.checkOffhand = checkOffhand;
    snap.throughWalls = throughWalls;
    return snap;
}

void ProjectileTrajectoryModule::loadConfig(const nlohmann::json& j) {
    Module::loadConfig(j);
    std::lock_guard lock(m_configMutex);

    readLineStyle(j, lineStyle);
    readColor(j, {"lineColor", "color"}, lineColor);
    readColor(j, {"entityHitColor", "hitColor"}, entityHitColor);
    readFirst(j, {"lineOpacity", "opacity"}, lineOpacity);
    readFirst(j, {"lineThickness", "thickness"}, lineThickness);
    readFirst(j, {"rainbow"}, rainbow);
    readFirst(j, {"rainbowSpeed"}, rainbowSpeed);

    readFirst(j, {"impactMarker", "showImpactMarker"}, impactMarker);
    readFirst(j, {"blockHighlight", "highlightBlock"}, blockHighlight);
    readColor(j, {"blockHighlightColor"}, blockHighlightColor);
    readFirst(j, {"blockHighlightOpacity"}, blockHighlightOpacity);

    readFirst(j, {"entityHighlight", "highlightEntity"}, entityHighlight);
    readColor(j, {"entityHighlightColor"}, entityHighlightColor);
    readFirst(j, {"entityHighlightOpacity"}, entityHighlightOpacity);

    readFirst(j, {"onlyWhenAiming", "onlyWhileAiming"}, onlyWhenAiming);
    readFirst(j, {"onlyOnEntityHit", "entityOnly"}, onlyOnEntityHit);
    readFirst(j, {"showBowsAndCrossbows"}, showBowsAndCrossbows);
    readFirst(j, {"showTridents"}, showTridents);
    readFirst(j, {"showThrowables"}, showThrowables);
    readFirst(j, {"showFishingRod"}, showFishingRod);
    readFirst(j, {"checkOffhand", "offhand"}, checkOffhand);
    readFirst(j, {"throughWalls"}, throughWalls);

    lineStyle = trajectory::safeLineStyle(lineStyle);
    lineOpacity = std::clamp(lineOpacity, 0.0f, 1.0f);
    lineThickness = std::clamp(lineThickness, trajectory::kMinLineThickness, trajectory::kMaxLineThickness);
    rainbowSpeed = std::clamp(rainbowSpeed, 0.05f, 1.0f);
    blockHighlightOpacity = std::clamp(blockHighlightOpacity, 0.0f, 1.0f);
    entityHighlightOpacity = std::clamp(entityHighlightOpacity, 0.0f, 1.0f);
    lineColor = 0xFF000000u | (lineColor & 0x00FFFFFFu);
    entityHitColor = 0xFF000000u | (entityHitColor & 0x00FFFFFFu);
    blockHighlightColor = 0xFF000000u | (blockHighlightColor & 0x00FFFFFFu);
    entityHighlightColor = 0xFF000000u | (entityHighlightColor & 0x00FFFFFFu);
}

void ProjectileTrajectoryModule::saveConfig(nlohmann::json& j) {
    Module::saveConfig(j);
    const ConfigSnapshot snap = snapshotConfig();

    j["lineStyle"] = trajectory::formatLineStyleRadio(snap.lineStyle);
    j["lineColor"] = trajectory::formatColorHex(snap.lineColor);
    j["entityHitColor"] = trajectory::formatColorHex(snap.entityHitColor);
    j["lineOpacity"] = snap.lineOpacity;
    j["lineThickness"] = snap.lineThickness;
    j["rainbow"] = snap.rainbow;
    j["rainbowSpeed"] = snap.rainbowSpeed;

    j["impactMarker"] = snap.impactMarker;
    j["blockHighlight"] = snap.blockHighlight;
    j["blockHighlightColor"] = trajectory::formatColorHex(snap.blockHighlightColor);
    j["blockHighlightOpacity"] = snap.blockHighlightOpacity;

    j["entityHighlight"] = snap.entityHighlight;
    j["entityHighlightColor"] = trajectory::formatColorHex(snap.entityHighlightColor);
    j["entityHighlightOpacity"] = snap.entityHighlightOpacity;

    j["onlyWhenAiming"] = snap.onlyWhenAiming;
    j["onlyOnEntityHit"] = snap.onlyOnEntityHit;
    j["showBowsAndCrossbows"] = snap.showBowsAndCrossbows;
    j["showTridents"] = snap.showTridents;
    j["showThrowables"] = snap.showThrowables;
    j["showFishingRod"] = snap.showFishingRod;
    j["checkOffhand"] = snap.checkOffhand;
    j["throughWalls"] = snap.throughWalls;
}
