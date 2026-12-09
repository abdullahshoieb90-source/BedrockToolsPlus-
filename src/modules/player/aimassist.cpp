#include "aimassist.hpp"

#include "../misc/overlay_toggle_button.hpp"

#include <bedrocktools/events/AttackEvent.hpp>
#include <bedrocktools/events/ClientInstanceUpdateEvent.hpp>
#include <bedrocktools/events/EventBus.hpp>
#include <bedrocktools/events/GameModeActionEvent.hpp>
#include <bedrocktools/events/LocalPlayerTickEvent.hpp>
#include <bedrocktools/events/ScreenStateEvent.hpp>
#include <bedrocktools/memory/Signatures.hpp>
#include <bedrocktools/sdk/Offsets.hpp>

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

using GetLocalPlayerFn = void* (*)(void* clientInstance);

constexpr std::size_t maxScannedActors = 128;
constexpr float scanRangePadding = 4.0f;
constexpr auto activeAimTimeout = std::chrono::milliseconds(150);
constexpr auto clientUpdateFreshWindow = std::chrono::milliseconds(120);
// Primary (left) mouse button. The launcher forwards the raw button index;
// 0 is the left/attack button in every input backend this project has
// shipped. The "While Holding Attack" activation is opt-in, so a backend
// that numbered buttons differently would only lose that one mode.
constexpr int primaryMouseButton = 0;

AimAssistModule* g_module = nullptr;

ApplyTurnDeltaFn s_applyTurnDelta = nullptr;
FetchNearbyFn s_fetchNearby = nullptr;
ActorIsPlayerFn s_actorIsPlayer = nullptr;
ActorIsInvisibleFn s_actorIsInvisible = nullptr;
IsSolidBlockingBlockFn s_isSolidBlockingBlock = nullptr;

struct RuntimeAimState {
    bool active = false;
    void* trackedPlayer = nullptr;
    const void* lockedActor = nullptr;
    Vec2 desiredAngles{0.0f, 0.0f};
    Clock::time_point lastTick{};
    Clock::time_point lastApply{};
    Clock::time_point lastClientUpdate{};
    // Combat context for the activation modes. Kept apart from the aim
    // lock above: losing a target must not forget that the player just
    // attacked, or "While Attacking" would flicker off between swings.
    bool hasAttack = false;
    Clock::time_point lastAttack{};
    bool attackHeld = false;
    autobow::PendingTurnTracker turnTracker{};
    // Velocity ramp/braking state for the smoothed pull. Reset with the
    // lock (clearAimLockLocked) and on target switch, like turnTracker.
    aimassist::AssistSmoother smoother{};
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
}

// Drops the current lock without forgetting the combat context (last
// attack time / held button), which outlives any single target.
void clearAimLockLocked() {
    g_state.active = false;
    g_state.trackedPlayer = nullptr;
    g_state.lockedActor = nullptr;
    g_state.desiredAngles = {0.0f, 0.0f};
    g_state.lastTick = {};
    g_state.lastApply = {};
    g_state.turnTracker.reset();
    g_state.smoother.reset();
}

bool activationSatisfiedLocked(const AimAssistModule::ConfigSnapshot& cfg,
                               Clock::time_point now) {
    bool attackFresh = false;
    if (g_state.hasAttack && g_state.lastAttack != Clock::time_point{}) {
        const float age = std::chrono::duration<float>(now - g_state.lastAttack).count();
        attackFresh = aimassist::isAttackFresh(age);
    }
    return aimassist::isActivationSatisfied(cfg.activation, attackFresh, g_state.attackHeld);
}

void applyAssistStep(void* localPlayer,
                     const Vec2& desiredAngles,
                     const AimAssistModule::ConfigSnapshot& cfg,
                     float dtSeconds,
                     autobow::PendingTurnTracker& tracker,
                     aimassist::AssistSmoother& smoother) {
    if (!s_applyTurnDelta || !isValidPtr(localPlayer)) return;
    Vec2 observedRot{};
    if (!readActorRotation(localPlayer, observedRot)) return;

    const Vec2 effectiveRot = tracker.effectiveRotation(observedRot, dtSeconds);
    // Velocity-smoothed step: same strength rate as the stateless
    // computeAssistStep, but the turn velocity ramps up/down with a
    // finite acceleration (growing with Strength) and brakes into the
    // target, instead of jumping straight to the rate cap.
    const autobow::TurnStep step = smoother.step(
        effectiveRot, desiredAngles, cfg.strength, cfg.assistPitch, dtSeconds);
    if (!step.shouldApply) return;

    s_applyTurnDelta(localPlayer, &step.turnDelta);
    tracker.recordApplied(step.rotationDelta);
}

} // namespace

AimAssistModule::AimAssistModule()
    : Module("AimAssist", "Gently pulls the crosshair toward a nearby player or mob inside a cone around where you are already looking (widenable to a full 360-degree circle).") {
    showInMenu = true;
    hideInHudEditor = true;
    g_module = this;
}

AimAssistModule::~AimAssistModule() {
    // Drop the on-screen keycap before the instance goes away: the launcher
    // holds a copy of the click callback until the button is unregistered.
    pl::modmenu::unregisterButton("aimassist_toggle");
    if (g_module == this) g_module = nullptr;
    clearRuntimeState();
}

void AimAssistModule::onInit() {
    resolveNativeFunctions();

    bedrocktools::events::bus().subscribe<bedrocktools::events::LocalPlayerTickEvent>(
        [this](auto& event) {
            if (g_module == this) onPlayerTick(event.player);
        });
    bedrocktools::events::bus().subscribe<bedrocktools::events::ClientInstanceUpdateEvent>(
        [this](auto& event) {
            if (g_module == this) onClientUpdate(event.clientInstance);
        });
    // "While Attacking" listens to both spellings of a swing: the melee
    // AttackEvent (published before GameMode::attack runs) and the
    // UseItemAsAttack / Attack game-mode actions. Marking the same
    // timestamp twice is harmless.
    bedrocktools::events::bus().subscribe<bedrocktools::events::AttackEvent>(
        [this](const auto&) {
            if (g_module == this) onAttack();
        });
    bedrocktools::events::bus().subscribe<bedrocktools::events::GameModeActionEvent>(
        [this](const auto& event) {
            if (g_module != this) return;
            if (event.action == bedrocktools::events::GameModeAction::Attack ||
                event.action == bedrocktools::events::GameModeAction::UseItemAsAttack) {
                onAttack();
            }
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
const std::string& aimKeycap(bool active) {
    static const std::string idle = overlaytoggle::keycapIcon(overlaytoggle::aimGlyph, false);
    static const std::string on = overlaytoggle::keycapIcon(overlaytoggle::aimGlyph, true);
    return active ? on : idle;
}

} // namespace

void AimAssistModule::syncScreenButton() {
    // The keycap shows `enabled`, the state that actually decides whether
    // the crosshair is being assisted -- not masterEnabled. The two only
    // differ while a keybind has the module suspended, and in that case
    // "off" is the truth.
    const int state = showScreenButton ? (enabled ? 1 : 0) : -1;
    if (m_buttonAppliedState == state) return;
    m_buttonAppliedState = state;

    const auto plan = overlaytoggle::planButton(showScreenButton, enabled,
                                                aimKeycap(false), aimKeycap(true),
                                                0.90f, 0.95f);
    m_buttonRegistered = overlaytoggle::applyButton(
        "aimassist_toggle", moduleId, "Aim Assist", "Aim", plan, [] {
            if (!g_module) return;
            g_module->setMasterEnabled(!g_module->masterEnabled);
            // setMasterEnabled only runs onEnable/onDisable when the effective
            // state actually moved; sync unconditionally so the keycap is
            // right even when a keybind is holding the module down.
            g_module->syncScreenButton();
        });
}

bool AimAssistModule::screenButtonRegistered() const noexcept {
    return m_buttonRegistered;
}

void AimAssistModule::onMenuRegistered() {
    syncScreenButton();
}

bool AimAssistModule::onMenuConfigChanged(std::string_view key, std::string_view value) {
    if (key != "showScreenButton") return false;
    {
        std::lock_guard lock(m_configMutex);
        showScreenButton = value == "true" || value == "1" || value == "on";
    }
    // Outside the config lock: rebuilding the keycap calls into the launcher.
    syncScreenButton();
    return true;
}

bool AimAssistModule::onMouseEvent(int button, bool isDown) {
    if (button != primaryMouseButton) return false;
    std::lock_guard lock(g_stateMutex);
    g_state.attackHeld = isDown;
    return false; // tracking only; never consume the click
}

void AimAssistModule::onAttack() {
    std::lock_guard lock(g_stateMutex);
    g_state.hasAttack = true;
    g_state.lastAttack = Clock::now();
}

void AimAssistModule::onEnable() {
    clearRuntimeState();
    syncScreenButton();
}

void AimAssistModule::onDisable() {
    clearRuntimeState();
    syncScreenButton();
}

void AimAssistModule::clearRuntimeState() {
    std::lock_guard lock(g_stateMutex);
    clearAimLockLocked();
    g_state.lastClientUpdate = {};
    g_state.hasAttack = false;
    g_state.lastAttack = {};
    g_state.attackHeld = false;
}

void AimAssistModule::onScreenStateChanged(bool opened) {
    if (opened) {
        clearRuntimeState();
    }
}

AimAssistModule::ConfigSnapshot AimAssistModule::snapshotConfig() const {
    std::lock_guard lock(m_configMutex);
    ConfigSnapshot snap{};
    snap.targetMode = autobow::safeTargetMode(targetMode);
    snap.priority = autobow::safePriority(priority);
    snap.aimPoint = autobow::safeAimPoint(aimPoint);
    snap.activation = aimassist::safeActivation(activation);
    snap.maxRange = aimassist::safeRange(maxRange);
    snap.fovAngle = aimassist::safeFovAngle(fovAngle);
    snap.strength = aimassist::safeStrength(strength);
    snap.assistPitch = assistPitch;
    snap.predictMovement = predictMovement;
    snap.requireLineOfSight = requireLineOfSight;
    snap.ignoreInvisible = ignoreInvisible;
    return snap;
}

void AimAssistModule::onPlayerTick(void* localPlayer) {
    if (!enabled || !isValidPtr(localPlayer)) {
        clearRuntimeState();
        return;
    }

    const ConfigSnapshot cfg = snapshotConfig();
    const auto now = Clock::now();

    {
        std::lock_guard lock(g_stateMutex);
        if (!activationSatisfiedLocked(cfg, now)) {
            // Not the moment to assist (yet). Keep the combat context so a
            // swing a few ticks ago still counts on the next tick.
            clearAimLockLocked();
            return;
        }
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

    aimassist::Config selCfg{};
    selCfg.targetMode = cfg.targetMode;
    selCfg.priority = cfg.priority;
    selCfg.aimPoint = cfg.aimPoint;
    selCfg.activation = cfg.activation;
    selCfg.maxRange = cfg.maxRange;
    selCfg.fovAngle = cfg.fovAngle;
    selCfg.strength = cfg.strength;
    selCfg.assistPitch = cfg.assistPitch;
    selCfg.predictMovement = cfg.predictMovement;
    selCfg.requireLineOfSight = cfg.requireLineOfSight;
    selCfg.ignoreInvisible = cfg.ignoreInvisible;

    const aimassist::SelectionResult result = aimassist::selectBestTarget(
        candidates, eye, playerRot, selCfg, sight, previousLocked);

    if (!result.found) {
        std::lock_guard lock(g_stateMutex);
        clearAimLockLocked();
        return;
    }

    bool applyNow = false;
    float dtSeconds = 0.05f;
    autobow::PendingTurnTracker trackerCopy{};
    aimassist::AssistSmoother smootherCopy{};

    {
        std::lock_guard lock(g_stateMutex);
        if (g_state.trackedPlayer != localPlayer) {
            g_state.turnTracker.reset();
            g_state.smoother.reset();
        }
        // A target switch restarts the velocity ramp: leftover velocity
        // toward the old target would read as a sideways jolt.
        if (g_state.lockedActor != result.actor) {
            g_state.smoother.reset();
        }
        g_state.active = true;
        g_state.trackedPlayer = localPlayer;
        g_state.lockedActor = result.actor;
        g_state.desiredAngles = result.desiredAngles;
        g_state.lastTick = now;

        const bool clientUpdateActive =
            g_state.lastClientUpdate != Clock::time_point{} &&
            (now - g_state.lastClientUpdate) <= clientUpdateFreshWindow;
        // Smooth (per-frame) application needs the client-update cadence;
        // without it a tick-only build still assists once per tick.
        applyNow = !clientUpdateActive;
        if (applyNow) {
            if (g_state.lastApply != Clock::time_point{}) {
                dtSeconds = std::chrono::duration<float>(now - g_state.lastApply).count();
            }
            g_state.lastApply = now;
            trackerCopy = g_state.turnTracker;
            smootherCopy = g_state.smoother;
        }
    }

    if (applyNow) {
        applyAssistStep(localPlayer, result.desiredAngles, cfg, dtSeconds, trackerCopy, smootherCopy);
        std::lock_guard lock(g_stateMutex);
        if (g_state.active && g_state.trackedPlayer == localPlayer) {
            g_state.turnTracker = trackerCopy;
            g_state.smoother = smootherCopy;
        }
    }
}

void AimAssistModule::onClientUpdate(void* clientInstance) {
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
    const ConfigSnapshot cfg = snapshotConfig();

    Vec2 desiredAngles{};
    float dtSeconds = 0.016f;
    autobow::PendingTurnTracker trackerCopy{};
    aimassist::AssistSmoother smootherCopy{};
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
            clearAimLockLocked();
            return;
        }
        // The attack window may have closed since the tick picked this
        // target; do not keep pulling on an expired swing.
        if (!activationSatisfiedLocked(cfg, now)) {
            clearAimLockLocked();
            return;
        }
        desiredAngles = g_state.desiredAngles;
        if (g_state.lastApply != Clock::time_point{}) {
            dtSeconds = std::chrono::duration<float>(now - g_state.lastApply).count();
        }
        g_state.lastApply = now;
        trackerCopy = g_state.turnTracker;
        smootherCopy = g_state.smoother;
        shouldRun = true;
    }

    if (!shouldRun) return;

    applyAssistStep(livePlayer, desiredAngles, cfg, dtSeconds, trackerCopy, smootherCopy);

    std::lock_guard lock(g_stateMutex);
    if (g_state.active && g_state.trackedPlayer == livePlayer) {
        g_state.turnTracker = trackerCopy;
        g_state.smoother = smootherCopy;
    }
}

void AimAssistModule::loadConfig(const nlohmann::json& j) {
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
    if (j.contains("activation")) {
        try {
            if (j["activation"].is_string()) {
                activation = aimassist::activationIndex(j["activation"].get<std::string>(), activation);
            } else if (j["activation"].is_number_integer()) {
                activation = aimassist::safeActivation(j["activation"].get<int>());
            }
        } catch (...) {}
    }
    if (j.contains("maxRange")) {
        try { maxRange = aimassist::safeRange(j["maxRange"].get<float>()); } catch (...) {}
    }
    if (j.contains("fovAngle")) {
        try { fovAngle = aimassist::safeFovAngle(j["fovAngle"].get<float>()); } catch (...) {}
    }
    if (j.contains("strength")) {
        try { strength = aimassist::safeStrength(j["strength"].get<float>()); } catch (...) {}
    }
    if (j.contains("assistPitch")) {
        try { assistPitch = j["assistPitch"].get<bool>(); } catch (...) {}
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
    if (j.contains("showScreenButton")) {
        try { showScreenButton = j["showScreenButton"].get<bool>(); } catch (...) {}
    }
    lock.unlock();
    // A stored config can hide the keycap, so re-apply it once the fields are in.
    syncScreenButton();
}

void AimAssistModule::saveConfig(nlohmann::json& j) {
    Module::saveConfig(j);
    std::lock_guard lock(m_configMutex);

    j["targetMode"] = autobow::targetModeRadioValue(targetMode);
    j["priority"] = autobow::priorityRadioValue(priority);
    j["aimPoint"] = autobow::aimPointRadioValue(aimPoint);
    j["activation"] = aimassist::activationRadioValue(activation);
    j["maxRange"] = aimassist::safeRange(maxRange);
    j["fovAngle"] = aimassist::safeFovAngle(fovAngle);
    j["strength"] = aimassist::safeStrength(strength);
    j["assistPitch"] = assistPitch;
    j["predictMovement"] = predictMovement;
    j["requireLineOfSight"] = requireLineOfSight;
    j["ignoreInvisible"] = ignoreInvisible;
    j["showScreenButton"] = showScreenButton;
}
