#include "autobow.hpp"

#include "overlay_toggle_button.hpp"

#include <bedrocktools/events/ClientInstanceUpdateEvent.hpp>
#include <bedrocktools/events/EventBus.hpp>
#include <bedrocktools/events/LocalPlayerTickEvent.hpp>
#include <bedrocktools/events/ScreenStateEvent.hpp>
#include <bedrocktools/memory/Signatures.hpp>
#include <bedrocktools/sdk/Offsets.hpp>
#include <pl/memory/Vtable.hpp>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace {

namespace off = bedrocktools::sdk::offsets;
using bedrocktools::sdk::AABB;
using bedrocktools::sdk::Vec2;
using bedrocktools::sdk::Vec3;
using Clock = std::chrono::steady_clock;

constexpr const char* kMinecraftLibrary = "libminecraftpe.so";
constexpr std::uintptr_t kTbiAddressMask = 0x00FFFFFFFFFFFFFFULL;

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

using ApplyTurnDeltaFn = void (*)(void* localPlayer, const Vec2* turnDelta);
using FetchNearbyFn = ActorVec (*)(void* actor, Vec3* extent, int actorType);
using ActorIsPlayerFn = bool (*)(void* actor);
using ActorIsInvisibleFn = bool (*)(void* actor);
using IsSolidBlockingBlockFn = bool (*)(void* region, const BlockPosI& pos);
using ItemStackBaseGetRawNameIdFn = std::string (*)(void* stack);

using GetLocalPlayerFn = void* (*)(void* clientInstance);
using GetCarriedItemFn = void* (*)(void* player);
using GetItemUseDurationFn = int (*)(void* player);
using GetDescriptionIdFn = const std::string& (*)(const void* item);

constexpr std::size_t maxScannedActors = 128;
constexpr float scanRangePadding = 4.0f;
constexpr auto activeAimTimeout = std::chrono::milliseconds(150);
constexpr auto clientUpdateFreshWindow = std::chrono::milliseconds(120);

AutoBowModule* g_module = nullptr;

ApplyTurnDeltaFn s_applyTurnDelta = nullptr;
FetchNearbyFn s_fetchNearby = nullptr;
ActorIsPlayerFn s_actorIsPlayer = nullptr;
ActorIsInvisibleFn s_actorIsInvisible = nullptr;
IsSolidBlockingBlockFn s_isSolidBlockingBlock = nullptr;
ItemStackBaseGetRawNameIdFn s_getRawNameId = nullptr;
std::uintptr_t s_bowAnimFrameFn = 0;
std::uintptr_t s_crossbowAnimFrameFn = 0;

struct RuntimeAimState {
    bool active = false;
    void* trackedPlayer = nullptr;
    const void* lockedActor = nullptr;
    Vec2 desiredAngles{0.0f, 0.0f};
    Clock::time_point lastTick{};
    Clock::time_point lastApply{};
    Clock::time_point lastClientUpdate{};
    autobow::PendingTurnTracker turnTracker{};
};

std::mutex g_stateMutex;
RuntimeAimState g_state{};

std::uintptr_t untagAddress(const void* ptr) noexcept {
    return reinterpret_cast<std::uintptr_t>(ptr) & kTbiAddressMask;
}

bool isValidPtr(const void* ptr) noexcept {
    // Strip ARM64 TBI / Android Scudo / MTE pointer tag bits [63:56].
    // On Android 11+ ARM64, heap allocations routinely carry a 0xB4 (or MTE)
    // top byte (e.g. 0xB400007xxxxxxxxx), so never apply a 48-bit upper cap.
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
    return readField(aabbComp, off::AABBShapeComponent::mAABB, outBox) && autobow::validBox(outBox);
}

bool readActorRotation(const void* actor, Vec2& outRot) noexcept {
    void* rotComp = nullptr;
    if (!readField(actor, off::Actor::mActorRotationComponent, rotComp) || !isValidPtr(rotComp)) {
        return false;
    }
    return readValue(rotComp, outRot) && autobow::finiteVec2(outRot);
}

Vec3 readActorVelocity(const void* actor) noexcept {
    void* svComp = nullptr;
    if (!readField(actor, off::Actor::mStateVectorComponent, svComp) || !isValidPtr(svComp)) {
        return {0.0f, 0.0f, 0.0f};
    }
    Vec3 cur{};
    Vec3 prev{};
    if (!readField(svComp, off::StateVectorComponent::mPosition, cur) ||
        !readField(svComp, off::StateVectorComponent::mPreviousPosition, prev)) {
        return {0.0f, 0.0f, 0.0f};
    }
    return {cur.x - prev.x, cur.y - prev.y, cur.z - prev.z};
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
    if (!context || !s_isSolidBlockingBlock) return false;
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

autobow::WeaponKind identifyHeldWeapon(void* stack, bool includeCrossbow) noexcept {
    if (!isValidPtr(stack)) return autobow::WeaponKind::None;

    std::uint8_t count = 0;
    if (!readField(stack, off::Inventory::ItemStackCount, count) || count == 0) {
        return autobow::WeaponKind::None;
    }

    void* item = readStackItem(stack);

    // Tier 1: Zero-allocation RTTI vtable comparison against 7BowItem / 12CrossbowItem.
    if (item && (s_bowAnimFrameFn != 0 || s_crossbowAnimFrameFn != 0)) {
        if (void* animFn = readVtableSlot(item, off::VTable::ItemGetAnimationFrameFor)) {
            const std::uintptr_t animAddr = untagAddress(animFn);
            if (s_bowAnimFrameFn != 0 && animAddr == (s_bowAnimFrameFn & kTbiAddressMask)) {
                return autobow::WeaponKind::Bow;
            }
            if (includeCrossbow && s_crossbowAnimFrameFn != 0 &&
                animAddr == (s_crossbowAnimFrameFn & kTbiAddressMask)) {
                return autobow::WeaponKind::Crossbow;
            }
        }
    }

    // Tier 2: ItemStackBase::getRawNameId ("bow" / "crossbow").
    if (s_getRawNameId) {
        try {
            const std::string rawName = s_getRawNameId(stack);
            const auto kind = autobow::classifyWeaponName(rawName, includeCrossbow);
            if (kind != autobow::WeaponKind::None) return kind;
            if (!rawName.empty()) return autobow::WeaponKind::None;
        } catch (...) {
            // Fall through to Item::getDescriptionId.
        }
    }

    // Tier 3: Item::getDescriptionId (vtable slot 5: "item.bow" / "item.crossbow").
    if (!item) return autobow::WeaponKind::None;
    void* descFn = readVtableSlot(item, off::Inventory::ItemGetDescriptionIdVtableIndex);
    if (!descFn) return autobow::WeaponKind::None;

    try {
        const std::string& descId = reinterpret_cast<GetDescriptionIdFn>(descFn)(item);
        if (descId.size() <= 128) {
            return autobow::classifyDescriptionId(descId, includeCrossbow);
        }
    } catch (...) {
        return autobow::WeaponKind::None;
    }
    return autobow::WeaponKind::None;
}

// Returns WeaponKind::Bow / Crossbow iff the player is actively drawing/loading
// that weapon right now (Player::getItemUseDuration() > 0).
autobow::WeaponKind activeDrawingWeapon(void* localPlayer, bool includeCrossbow) noexcept {
    if (!isValidPtr(localPlayer) || isActorRemoved(localPlayer)) {
        return autobow::WeaponKind::None;
    }

    // Fast path: 1 vtable call rejects idle gameplay with negligible overhead.
    void* useDurationFn = readVtableSlot(localPlayer, off::VTable::PlayerGetItemUseDuration);
    if (!useDurationFn) return autobow::WeaponKind::None;
    const int remainingUseTicks = reinterpret_cast<GetItemUseDurationFn>(useDurationFn)(localPlayer);
    if (remainingUseTicks <= 0) return autobow::WeaponKind::None;

    void* carriedFn = readVtableSlot(localPlayer, off::VTable::PlayerGetCarriedItem);
    if (!carriedFn) return autobow::WeaponKind::None;
    void* carriedStack = reinterpret_cast<GetCarriedItemFn>(carriedFn)(localPlayer);
    return identifyHeldWeapon(carriedStack, includeCrossbow);
}

void resolveNativeFunctions() {
    auto resolve = [](bedrocktools::memory::SignatureId id) -> std::uintptr_t {
        return bedrocktools::memory::resolve(id);
    };
    s_applyTurnDelta = reinterpret_cast<ApplyTurnDeltaFn>(
        resolve(bedrocktools::memory::SignatureId::LocalPlayerApplyTurnDelta));
    s_fetchNearby = reinterpret_cast<FetchNearbyFn>(
        resolve(bedrocktools::memory::SignatureId::ActorFetchNearbyActorsSorted));
    s_actorIsPlayer = reinterpret_cast<ActorIsPlayerFn>(
        resolve(bedrocktools::memory::SignatureId::ActorIsPlayer));
    s_actorIsInvisible = reinterpret_cast<ActorIsInvisibleFn>(
        resolve(bedrocktools::memory::SignatureId::ActorIsInvisible));
    s_isSolidBlockingBlock = reinterpret_cast<IsSolidBlockingBlockFn>(
        resolve(bedrocktools::memory::SignatureId::BlockSourceIsSolidBlockingBlock));
    s_getRawNameId = reinterpret_cast<ItemStackBaseGetRawNameIdFn>(
        resolve(bedrocktools::memory::SignatureId::ItemStackBaseGetRawNameId));
    s_bowAnimFrameFn = pl::memory::resolveVtableFunction(
        "7BowItem", off::VTable::ItemGetAnimationFrameFor, kMinecraftLibrary);
    s_crossbowAnimFrameFn = pl::memory::resolveVtableFunction(
        "12CrossbowItem", off::VTable::ItemGetAnimationFrameFor, kMinecraftLibrary);
}

void applyTurnDeltaStep(void* localPlayer,
                        const Vec2& desiredAngles,
                        const AutoBowModule::ConfigSnapshot& cfg,
                        float dtSeconds,
                        autobow::PendingTurnTracker& tracker) {
    if (!s_applyTurnDelta || !isValidPtr(localPlayer)) return;
    Vec2 observedRot{};
    if (!readActorRotation(localPlayer, observedRot)) return;

    const Vec2 effectiveRot = tracker.effectiveRotation(observedRot, dtSeconds);
    const autobow::TurnStep step = autobow::computeTurnStep(
        effectiveRot, desiredAngles, cfg.smoothAim, cfg.smoothAimSpeed, dtSeconds);
    if (!step.shouldApply) return;

    s_applyTurnDelta(localPlayer, &step.turnDelta);
    tracker.recordApplied(step.rotationDelta);
}

} // namespace

AutoBowModule::AutoBowModule()
    : Module("AutoBow", "Automatically aims the crosshair at a nearby player or mob while drawing a bow.") {
    showInMenu = true;
    hideInHudEditor = true;
    g_module = this;
}

AutoBowModule::~AutoBowModule() {
    // Drop the on-screen keycap before the instance goes away: the launcher
    // holds a copy of the click callback until the button is unregistered.
    pl::modmenu::unregisterButton("autobow_toggle");
    if (g_module == this) g_module = nullptr;
    clearRuntimeState();
}

void AutoBowModule::onInit() {
    resolveNativeFunctions();

    bedrocktools::events::bus().subscribe<bedrocktools::events::LocalPlayerTickEvent>(
        [this](auto& event) {
            if (g_module == this) onPlayerTick(event.player);
        });
    bedrocktools::events::bus().subscribe<bedrocktools::events::ClientInstanceUpdateEvent>(
        [this](auto& event) {
            if (g_module == this) onClientUpdate(event.clientInstance);
        });
    bedrocktools::events::bus().subscribe<bedrocktools::events::ScreenStateEvent>(
        [this](const auto& event) {
            if (g_module == this) {
                onScreenStateChanged(event.phase == bedrocktools::events::ScreenPhase::Opened);
            }
        });
}

namespace {

// Built once: the launcher caches a rasterized icon per definition, so handing
// it byte-identical SVGs keeps a re-register free.
const std::string& bowKeycap(bool active) {
    static const std::string idle = overlaytoggle::keycapIcon(overlaytoggle::bowGlyph, false);
    static const std::string on = overlaytoggle::keycapIcon(overlaytoggle::bowGlyph, true);
    return active ? on : idle;
}

} // namespace

void AutoBowModule::syncScreenButton() {
    // The keycap shows `enabled`, the state that actually decides whether the
    // crosshair is being aimed -- not masterEnabled. The two only differ while
    // a keybind has the module suspended, and in that case "off" is the truth.
    const int state = showScreenButton ? (enabled ? 1 : 0) : -1;
    if (m_buttonAppliedState == state) return;
    m_buttonAppliedState = state;

    const auto plan = overlaytoggle::planButton(showScreenButton, enabled,
                                                bowKeycap(false), bowKeycap(true),
                                                0.90f, 0.95f);
    m_buttonRegistered = overlaytoggle::applyButton(
        "autobow_toggle", moduleId, "Auto Bow", "Bow", plan, [] {
            if (!g_module) return;
            g_module->setMasterEnabled(!g_module->masterEnabled);
            // setMasterEnabled only runs onEnable/onDisable when the effective
            // state actually moved; sync unconditionally so the keycap is
            // right even when a keybind is holding the module down.
            g_module->syncScreenButton();
        });
}

bool AutoBowModule::screenButtonRegistered() const noexcept {
    return m_buttonRegistered;
}

void AutoBowModule::onMenuRegistered() {
    syncScreenButton();
}

bool AutoBowModule::onMenuConfigChanged(std::string_view key, std::string_view value) {
    if (key != "showScreenButton") return false;
    {
        std::lock_guard lock(m_configMutex);
        showScreenButton = value == "true" || value == "1" || value == "on";
    }
    // Outside the config lock: rebuilding the keycap calls into the launcher.
    syncScreenButton();
    return true;
}

void AutoBowModule::onEnable() {
    clearRuntimeState();
    syncScreenButton();
}

void AutoBowModule::onDisable() {
    clearRuntimeState();
    syncScreenButton();
}

void AutoBowModule::clearRuntimeState() {
    std::lock_guard lock(g_stateMutex);
    g_state.active = false;
    g_state.trackedPlayer = nullptr;
    g_state.lockedActor = nullptr;
    g_state.desiredAngles = {0.0f, 0.0f};
    g_state.lastTick = {};
    g_state.lastApply = {};
    g_state.turnTracker.reset();
}

void AutoBowModule::onScreenStateChanged(bool opened) {
    if (opened) {
        clearRuntimeState();
    }
}

AutoBowModule::ConfigSnapshot AutoBowModule::snapshotConfig() const {
    std::lock_guard lock(m_configMutex);
    ConfigSnapshot snap{};
    snap.targetMode = autobow::safeTargetMode(targetMode);
    snap.priority = autobow::safePriority(priority);
    snap.aimPoint = autobow::safeAimPoint(aimPoint);
    snap.maxRange = autobow::safeRange(maxRange);
    snap.fovAngle = autobow::safeFovAngle(fovAngle);
    snap.smoothAim = smoothAim;
    snap.smoothAimSpeed = autobow::safeSmoothSpeed(smoothAimSpeed);
    snap.gravityCompensation = gravityCompensation;
    snap.predictMovement = predictMovement;
    snap.requireLineOfSight = requireLineOfSight;
    snap.ignoreInvisible = ignoreInvisible;
    snap.includeCrossbow = includeCrossbow;
    return snap;
}

void AutoBowModule::onPlayerTick(void* localPlayer) {
    if (!enabled || !isValidPtr(localPlayer)) {
        clearRuntimeState();
        return;
    }

    const ConfigSnapshot cfg = snapshotConfig();
    const autobow::WeaponKind weapon = activeDrawingWeapon(localPlayer, cfg.includeCrossbow);
    if (weapon == autobow::WeaponKind::None) {
        clearRuntimeState();
        return;
    }

    AABB playerBox{};
    Vec2 playerRot{};
    if (!readActorBounds(localPlayer, playerBox) || !readActorRotation(localPlayer, playerRot)) {
        clearRuntimeState();
        return;
    }
    if (!s_fetchNearby) {
        clearRuntimeState();
        return;
    }

    const Vec3 eye = autobow::eyePosition(playerBox);
    const float scanExtent = cfg.maxRange + scanRangePadding;
    Vec3 extent{scanExtent, scanExtent, scanExtent};
    const ActorVec actors = s_fetchNearby(localPlayer, &extent, 1);

    std::vector<autobow::TargetCandidate> candidates;
    if (isValidPtr(actors.begin) && actors.end > actors.begin) {
        const std::size_t count = std::min(
            static_cast<std::size_t>(actors.end - actors.begin), maxScannedActors);
        candidates.reserve(count);
        for (std::size_t i = 0; i < count; ++i) {
            void* actor = actors.begin[i].mActor;
            if (!isValidPtr(actor) || actor == localPlayer) continue;
            if (isActorRemoved(actor)) continue;

            std::uint32_t categories = 0;
            if (!readField(actor, off::Actor::mCategories, categories)) continue;

            const bool isPlayer = (s_actorIsPlayer && s_actorIsPlayer(actor)) ||
                                  ((categories & off::ActorCategories::IsPlayer) != 0);
            const bool isMob = !isPlayer && ((categories & off::ActorCategories::IsMob) != 0);
            if (!isPlayer && !isMob) continue;

            AABB box{};
            if (!readActorBounds(actor, box)) continue;

            const bool isInvisible = cfg.ignoreInvisible && s_actorIsInvisible && s_actorIsInvisible(actor);

            autobow::TargetCandidate cand{};
            cand.actor = actor;
            cand.box = box;
            cand.velocity = cfg.predictMovement ? readActorVelocity(actor) : Vec3{0.0f, 0.0f, 0.0f};
            cand.isPlayer = isPlayer;
            cand.isMob = isMob;
            cand.isInvisible = isInvisible;
            candidates.push_back(cand);
        }
    }

    autobow::SightTest sight{};
    if (cfg.requireLineOfSight && s_isSolidBlockingBlock) {
        if (void* region = readBlockSource(localPlayer)) {
            sight = {region, &querySolidBlock};
        }
    }

    const void* previousLocked = nullptr;
    {
        std::lock_guard lock(g_stateMutex);
        if (g_state.trackedPlayer == localPlayer) {
            previousLocked = g_state.lockedActor;
        }
    }

    autobow::TargetSelectionConfig selCfg{};
    selCfg.targetMode = cfg.targetMode;
    selCfg.priority = cfg.priority;
    selCfg.aimPoint = cfg.aimPoint;
    selCfg.maxRange = cfg.maxRange;
    selCfg.fovAngle = cfg.fovAngle;
    selCfg.gravityCompensation = cfg.gravityCompensation;
    selCfg.predictMovement = cfg.predictMovement;
    selCfg.requireLineOfSight = cfg.requireLineOfSight;
    selCfg.ignoreInvisible = cfg.ignoreInvisible;
    selCfg.launchSpeed = autobow::launchSpeedForWeapon(weapon);

    const autobow::TargetSelectionResult result = autobow::selectBestTarget(
        candidates, eye, playerRot, selCfg, sight, previousLocked);

    if (!result.found) {
        clearRuntimeState();
        return;
    }

    const auto now = Clock::now();
    bool applyNow = false;
    float dtSeconds = 0.05f;
    autobow::PendingTurnTracker trackerCopy{};

    {
        std::lock_guard lock(g_stateMutex);
        if (g_state.trackedPlayer != localPlayer) {
            g_state.turnTracker.reset();
        }
        g_state.active = true;
        g_state.trackedPlayer = localPlayer;
        g_state.lockedActor = result.actor;
        g_state.desiredAngles = result.desiredAngles;
        g_state.lastTick = now;

        const bool clientUpdateActive =
            g_state.lastClientUpdate != Clock::time_point{} &&
            (now - g_state.lastClientUpdate) <= clientUpdateFreshWindow;
        applyNow = !cfg.smoothAim || !clientUpdateActive;
        if (applyNow) {
            if (g_state.lastApply != Clock::time_point{}) {
                dtSeconds = std::chrono::duration<float>(now - g_state.lastApply).count();
            }
            g_state.lastApply = now;
            trackerCopy = g_state.turnTracker;
        }
    }

    if (applyNow) {
        applyTurnDeltaStep(localPlayer, result.desiredAngles, cfg, dtSeconds, trackerCopy);
        std::lock_guard lock(g_stateMutex);
        if (g_state.active && g_state.trackedPlayer == localPlayer) {
            g_state.turnTracker = trackerCopy;
        }
    }
}

void AutoBowModule::onClientUpdate(void* clientInstance) {
    if (!enabled || !isValidPtr(clientInstance)) {
        return;
    }

    void* getLpFn = readVtableSlot(clientInstance, off::VTable::ClientInstanceGetLocalPlayer);
    if (!getLpFn) return;
    void* livePlayer = reinterpret_cast<GetLocalPlayerFn>(getLpFn)(clientInstance);
    if (!isValidPtr(livePlayer)) {
        clearRuntimeState();
        return;
    }

    const auto now = Clock::now();

    Vec2 desiredAngles{};
    float dtSeconds = 0.016f;
    autobow::PendingTurnTracker trackerCopy{};
    bool shouldRun = false;

    {
        std::lock_guard lock(g_stateMutex);
        if (g_state.trackedPlayer == livePlayer) {
            g_state.lastClientUpdate = now;
        }
        if (!g_state.active || g_state.trackedPlayer != livePlayer) {
            return;
        }
        if (g_state.lastTick == Clock::time_point{} || (now - g_state.lastTick) > activeAimTimeout) {
            g_state.active = false;
            g_state.lockedActor = nullptr;
            g_state.turnTracker.reset();
            return;
        }
        desiredAngles = g_state.desiredAngles;
        if (g_state.lastApply != Clock::time_point{}) {
            dtSeconds = std::chrono::duration<float>(now - g_state.lastApply).count();
        }
        g_state.lastApply = now;
        trackerCopy = g_state.turnTracker;
        shouldRun = true;
    }

    if (!shouldRun) return;

    const ConfigSnapshot cfg = snapshotConfig();
    if (activeDrawingWeapon(livePlayer, cfg.includeCrossbow) == autobow::WeaponKind::None) {
        clearRuntimeState();
        return;
    }

    applyTurnDeltaStep(livePlayer, desiredAngles, cfg, dtSeconds, trackerCopy);

    std::lock_guard lock(g_stateMutex);
    if (g_state.active && g_state.trackedPlayer == livePlayer) {
        g_state.turnTracker = trackerCopy;
    }
}

void AutoBowModule::loadConfig(const nlohmann::json& j) {
    Module::loadConfig(j);
    std::unique_lock lock(m_configMutex);

    if (j.contains("targetMode")) {
        try {
            if (j["targetMode"].is_string()) {
                targetMode = autobow::targetModeIndex(j["targetMode"].get<std::string>(), targetMode);
            } else if (j["targetMode"].is_number_integer()) {
                targetMode = autobow::safeTargetMode(j["targetMode"].get<int>());
            }
        } catch (...) {}
    }
    if (j.contains("priority")) {
        try {
            if (j["priority"].is_string()) {
                priority = autobow::priorityIndex(j["priority"].get<std::string>(), priority);
            } else if (j["priority"].is_number_integer()) {
                priority = autobow::safePriority(j["priority"].get<int>());
            }
        } catch (...) {}
    }
    if (j.contains("aimPoint")) {
        try {
            if (j["aimPoint"].is_string()) {
                aimPoint = autobow::aimPointIndex(j["aimPoint"].get<std::string>(), aimPoint);
            } else if (j["aimPoint"].is_number_integer()) {
                aimPoint = autobow::safeAimPoint(j["aimPoint"].get<int>());
            }
        } catch (...) {}
    }
    if (j.contains("maxRange")) {
        try { maxRange = autobow::safeRange(j["maxRange"].get<float>()); } catch (...) {}
    }
    if (j.contains("fovAngle")) {
        try { fovAngle = autobow::safeFovAngle(j["fovAngle"].get<float>()); } catch (...) {}
    }
    if (j.contains("smoothAim")) {
        try { smoothAim = j["smoothAim"].get<bool>(); } catch (...) {}
    }
    if (j.contains("smoothAimSpeed")) {
        try { smoothAimSpeed = autobow::safeSmoothSpeed(j["smoothAimSpeed"].get<float>()); } catch (...) {}
    }
    if (j.contains("gravityCompensation")) {
        try { gravityCompensation = j["gravityCompensation"].get<bool>(); } catch (...) {}
    }
    if (j.contains("predictMovement")) {
        try { predictMovement = j["predictMovement"].get<bool>(); } catch (...) {}
    }
    if (j.contains("requireLineOfSight")) {
        try { requireLineOfSight = j["requireLineOfSight"].get<bool>(); } catch (...) {}
    }
    if (j.contains("ignoreInvisible")) {
        try { ignoreInvisible = j["ignoreInvisible"].get<bool>(); } catch (...) {}
    }
    if (j.contains("includeCrossbow")) {
        try { includeCrossbow = j["includeCrossbow"].get<bool>(); } catch (...) {}
    }
    if (j.contains("showScreenButton")) {
        try { showScreenButton = j["showScreenButton"].get<bool>(); } catch (...) {}
    }
    lock.unlock();
    // A stored config can hide the keycap, so re-apply it once the fields are in.
    syncScreenButton();
}

void AutoBowModule::saveConfig(nlohmann::json& j) {
    Module::saveConfig(j);
    std::lock_guard lock(m_configMutex);

    j["targetMode"] = autobow::targetModeRadioValue(targetMode);
    j["priority"] = autobow::priorityRadioValue(priority);
    j["aimPoint"] = autobow::aimPointRadioValue(aimPoint);
    j["maxRange"] = autobow::safeRange(maxRange);
    j["fovAngle"] = autobow::safeFovAngle(fovAngle);
    j["smoothAim"] = smoothAim;
    j["smoothAimSpeed"] = autobow::safeSmoothSpeed(smoothAimSpeed);
    j["gravityCompensation"] = gravityCompensation;
    j["predictMovement"] = predictMovement;
    j["requireLineOfSight"] = requireLineOfSight;
    j["ignoreInvisible"] = ignoreInvisible;
    j["includeCrossbow"] = includeCrossbow;
    j["showScreenButton"] = showScreenButton;
}
