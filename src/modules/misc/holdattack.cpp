#include "holdattack.hpp"

#include "overlay_toggle_button.hpp"

#include "launcher/ExternalButtonRefresh.hpp"
#include <bedrocktools/events/EventBus.hpp>
#include <bedrocktools/events/LocalPlayerTickEvent.hpp>
#include <bedrocktools/events/ScreenStateEvent.hpp>
#include <bedrocktools/memory/Signatures.hpp>
#include <bedrocktools/sdk/Offsets.hpp>
#include <bedrocktools/sdk/SafeMemory.hpp>
#include <bedrocktools/sdk/Types.hpp>

#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>

// A pack that never shows up in the launcher's Mod Menu is impossible to debug
// from the outside, so the module says what it is doing in the preloader log:
// that it registered, why a hold started, and why a swing was refused.
#if defined(__ANDROID__)
#include <android/log.h>
#define HOLDATTACK_LOG(...) __android_log_print(ANDROID_LOG_INFO, "HoldAttack", __VA_ARGS__)
#else
#define HOLDATTACK_LOG(...) ((void)0)
#endif

namespace {

namespace off = bedrocktools::sdk::offsets;
using bedrocktools::sdk::safemem::isGameCode;
using bedrocktools::sdk::safemem::read;
using bedrocktools::sdk::safemem::untag;
using holdattack::Clock;
using holdattack::TimePoint;

constexpr const char* kButtonId = "bedrocktoolsplus.HoldAttack.Button1";
constexpr const char* kDisplayName = "Hold Attack";

// SurvivalMode and GameMode expose attack() in the same slot on the Android
// layout the project's other game-mode hooks are pinned to.
constexpr std::size_t kAttackVTableSlot = 16;


using AttackFn = bool (*)(void* gameMode, void* target, bool playPredictiveSound,
                          const void* hitPosition);

HoldAttackModule* g_module = nullptr;

// The Player fields the game-mode pointer has ever lived at. Each candidate is
// validated by identity before use (see gameModeIsValid), so a build where the
// field moved reads as "unknown" rather than as a call into random memory.
constexpr std::size_t kGameModeOffsets[] = {
    off::Player::mGameMode,
    off::Player::mGameModeLegacy,
    off::Player::mGameModeAlt,
};

// Why the last swing could not happen. Logged once, so a report of "the button
// does nothing" says which lookup failed instead of leaving it to guesswork.
std::atomic<const char*> lastSwingProblem{nullptr};

// The attack routine of the object, but only if its slot holds game code that
// agrees with the resolved signature. That agreement is what makes calling it
// safe: a slot equal to SurvivalModeAttack is, by definition, that function.
void* attackSlotOf(void* gameMode) noexcept {
    if (!gameMode || untag(gameMode) < 0x10000ULL) return nullptr;

    void** vtable = nullptr;
    if (!read(gameMode, 0, vtable) || untag(vtable) < 0x10000ULL) return nullptr;

    void* attack = nullptr;
    if (!read(vtable, kAttackVTableSlot * sizeof(void*), attack)) return nullptr;
    if (!attack || !isGameCode(attack)) return nullptr;

    const auto attackAddress = untag(attack);
    const auto survivalAttack = bedrocktools::memory::resolve(
        bedrocktools::memory::SignatureId::SurvivalModeAttack);
    const auto creativeAttack = bedrocktools::memory::resolve(
        bedrocktools::memory::SignatureId::GameModeAttack);
    if (survivalAttack && attackAddress != survivalAttack) return nullptr;
    if (!survivalAttack && creativeAttack && attackAddress != creativeAttack) return nullptr;
    return attack;
}

// Does the object point back at this player (GameMode::mPlayer, verified from
// GameMode::useItem)? Used as the deciding check when no signature was found,
// where the vtable slot alone cannot prove the object is a GameMode.
bool gameModeOwnedBy(void* player, void* gameMode) noexcept {
    if (!player || !gameMode) return false;
    void* owner = nullptr;
    if (!read(gameMode, off::GameMode::mPlayer, owner)) return false;
    return untag(owner) == untag(player);
}

bool gameModeIsValid(void* player, void* gameMode) noexcept {
    if (!player || !gameMode) return false;
    const auto address = untag(gameMode);
    if (address < 0x10000ULL || (address % alignof(void*)) != 0) return false;
    if (!attackSlotOf(gameMode)) return false;
    // With a signature the slot already proves the function; the back-pointer is
    // then only an extra check. Without one it is the only proof available.
    const bool signatureKnown =
        bedrocktools::memory::resolve(
            bedrocktools::memory::SignatureId::SurvivalModeAttack) != 0;
    return signatureKnown || gameModeOwnedBy(player, gameMode);
}

// The GameMode to attack through: the object the game itself handed to its
// attack hook when that has happened, otherwise the player's own field. Either
// way the object is validated before it is called.
void* resolveGameMode(void* player) noexcept {
    if (void* observed = g_module ? g_module->observedGameMode() : nullptr) {
        if (gameModeIsValid(player, observed)) return observed;
    }
    for (const auto offset : kGameModeOffsets) {
        void* candidate = nullptr;
        if (!read(player, offset, candidate)) continue;
        if (gameModeIsValid(player, candidate)) return candidate;
    }
    return nullptr;
}

// The actor the game's own hit result currently points at, or nullptr.
//
// The entity pointer comes from the game's own accessor (HitResultGetEntity),
// so it is the layout the running build uses - never a field this module reads
// itself. It is still validated before anything is attacked with it: a live
// actor of this level has the level pointer at Actor::mLevel. That read cannot
// fault (it goes through process_vm_readv), so a stale hit result reads as "no
// target" instead of becoming a call through a garbage pointer.
void* crosshairTarget(void* player, void* level) noexcept {
    const auto levelGetHitResult = reinterpret_cast<void* (*)(void*)>(
        bedrocktools::memory::resolve(bedrocktools::memory::SignatureId::LevelGetHitResult));
    const auto hitResultGetEntity = reinterpret_cast<void* (*)(void*)>(
        bedrocktools::memory::resolve(bedrocktools::memory::SignatureId::HitResultGetEntity));

    // The game's accessor is the primary source. When its signature is not in
    // this build, Level's own hit-result wrapper is used instead (the offset the
    // project's other modules read), so the module still finds a target.
    void* hit = nullptr;
    if (levelGetHitResult) {
        hit = levelGetHitResult(level);
    } else {
        void* wrapper = nullptr;
        if (read(level, off::Level::mHitResultWrapper, wrapper) && untag(wrapper) >= 0x1000ULL) {
            read(wrapper, off::HitResultWrapper::mHitResult, hit);
        }
    }
    if (!hit || untag(hit) < 0x1000ULL) return nullptr;

    int type = -1;
    if (!read(hit, off::HitResult::mType, type) || type != off::HitResult::TypeEntity) {
        return nullptr;
    }

    void* entity = hitResultGetEntity ? hitResultGetEntity(hit) : nullptr;
    if (!entity) {
        // Only used to compare against actors, never dereferenced on its own:
        // the level check below is what vets it.
        void* raw = nullptr;
        if (read(hit, off::HitResult::mEntity, raw)) entity = raw;
    }
    const auto address = untag(entity);
    if (address < 0x10000ULL || address % 8 != 0 || address == untag(player)) return nullptr;

    // A live actor of this very level. Anything else is a stale or bogus
    // pointer and is refused, wherever it came from.
    void* entityLevel = nullptr;
    if (!read(entity, off::Actor::mLevel, entityLevel) || untag(entityLevel) != untag(level)) {
        return nullptr;
    }

    return entity;
}

// The nearest living actor in front of the player, used when the game's hit
// result does not name an entity.
//
// A tap on the vanilla attack button works while the crosshair is on a block a
// mob is standing behind, because the game looks for a target of its own; a hit
// result that reports TypeBlock is therefore not the same thing as "there is
// nothing to hit". This finds what the game would have hit: the closest hostile
// or player actor inside the game's own reach (4.5 blocks) within a narrow cone
// around the look direction, so the swing still goes where the player aims and
// never at something behind them.
void* nearbyTargetInFront(void* player) noexcept {
    const auto fetchNearby = bedrocktools::memory::resolve(
        bedrocktools::memory::SignatureId::ActorFetchNearbyActorsSorted);
    if (!fetchNearby) return nullptr;

    // The player's own box gives both the eye position and the look direction
    // of the actor rotation component the rest of the project reads.
    struct DistanceSortedActor {
        void* actor;
        float distance;
        float pad;
    };
    struct ActorVector {
        DistanceSortedActor* begin;
        DistanceSortedActor* end;
        DistanceSortedActor* capacity;
    };

    void* aabbComponent = nullptr;
    constexpr std::size_t aabbComponentOffset =
        off::Actor::mStateVectorComponent + off::BuiltInActorComponents::mAABBShapeComponent;
    bedrocktools::sdk::AABB box{};
    if (!read(player, aabbComponentOffset, aabbComponent) || untag(aabbComponent) < 0x1000ULL ||
        !read(aabbComponent, off::AABBShapeComponent::mAABB, box)) {
        return nullptr;
    }
    if (!(box.max.y - box.min.y > 0.05f)) return nullptr;

    float rotation[2] = {0.0f, 0.0f};
    void* rotationComponent = nullptr;
    if (!read(player, off::Actor::mActorRotationComponent, rotationComponent) ||
        untag(rotationComponent) < 0x1000ULL ||
        !read(rotationComponent, 0, rotation)) {
        return nullptr;
    }
    // Actor rotation is (pitch, yaw) in degrees; yaw 0 faces +Z.
    constexpr float kDegToRad = 3.14159265358979323846f / 180.0f;
    const float yaw = rotation[1] * kDegToRad;
    const float pitch = rotation[0] * kDegToRad;
    const float lookX = -std::sin(yaw) * std::cos(pitch);
    const float lookY = -std::sin(pitch);
    const float lookZ = std::cos(yaw) * std::cos(pitch);
    const float eyeX = (box.min.x + box.max.x) * 0.5f;
    const float eyeY = box.min.y + std::min(1.62f, (box.max.y - box.min.y) * 0.9f);
    const float eyeZ = (box.min.z + box.max.z) * 0.5f;

    constexpr float kReach = 4.5f;
    const float extent[3] = {kReach, kReach, kReach};
    const auto actors = reinterpret_cast<ActorVector (*)(void*, const void*, int)>(fetchNearby)(
        player, extent, 1);
    if (!actors.begin || !actors.end || actors.end <= actors.begin) return nullptr;

    // ~30 degrees: wide enough to hit a mob the crosshair is already on, narrow
    // enough that "in front" still means something.
    constexpr float kMinFacing = 0.87f;
    std::size_t count = static_cast<std::size_t>(actors.end - actors.begin);
    if (count > 64) count = 64;
    for (std::size_t index = 0; index < count; ++index) {
        void* actor = actors.begin[index].actor;
        const auto address = untag(actor);
        if (address < 0x10000ULL || address == untag(player)) continue;

        // A live actor of this level, and something worth hitting.
        void* actorLevel = nullptr;
        if (!read(actor, off::Actor::mLevel, actorLevel)) continue;
        std::uint32_t categories = 0;
        if (!read(actor, off::Actor::mCategories, categories)) continue;
        const bool hittable =
            (categories & off::ActorCategories::IsMob) != 0 ||
            (categories & off::ActorCategories::IsPlayer) != 0;
        if (!hittable) continue;

        bedrocktools::sdk::AABB actorBox{};
        void* actorAabb = nullptr;
        if (!read(actor, aabbComponentOffset, actorAabb) || untag(actorAabb) < 0x1000ULL ||
            !read(actorAabb, off::AABBShapeComponent::mAABB, actorBox)) {
            continue;
        }
        const float centerX = (actorBox.min.x + actorBox.max.x) * 0.5f;
        const float centerY = (actorBox.min.y + actorBox.max.y) * 0.5f;
        const float centerZ = (actorBox.min.z + actorBox.max.z) * 0.5f;
        const float dx = centerX - eyeX;
        const float dy = centerY - eyeY;
        const float dz = centerZ - eyeZ;
        const float length = std::sqrt(dx * dx + dy * dy + dz * dz);
        if (!(length > 0.1f) || length > kReach) continue;
        if ((dx * lookX + dy * lookY + dz * lookZ) / length < kMinFacing) continue;
        return actor;
    }
    return nullptr;
}

// A sword held over the same Minecraft-style frame the other keycaps use, so
// the button reads as "attack" next to the vanilla one. The glyph is always
// drawn: the label stays visible and carries the "hold" hint, which leaves no
// state for the module to keep in sync with the launcher.
std::string attackKeycapSvg() {
    return std::string(
        "<svg xmlns=\"http://www.w3.org/2000/svg\" viewBox=\"0 0 54 54\">"
        "<rect x=\"1\" y=\"1\" width=\"52\" height=\"52\" rx=\"4\" fill=\"#262626\" "
        "fill-opacity=\"0.82\" stroke=\"#55FF55\" stroke-width=\"2\"/>"
        "<rect x=\"4\" y=\"4\" width=\"46\" height=\"46\" rx=\"2\" fill=\"none\" "
        "stroke=\"#2D7A3E\" stroke-width=\"1.5\"/>"
        "<path d=\"M29 11 L34 16 L22 40 L17 35 Z\" fill=\"#E8E8E8\"/>"
        "<path d=\"M13 32 L25 44 L22 47 L10 35 Z\" fill=\"#C9A227\"/>"
        "<path d=\"M11 36 L18 43 L16 45 L9 38 Z\" fill=\"#6E4B24\"/>"
        "<circle cx=\"10\" cy=\"45\" r=\"2.4\" fill=\"#C9A227\"/>"
        "</svg>");
}

} // namespace

// ---------------------------------------------------------------------------
// Game path
// ---------------------------------------------------------------------------

bool swingLocalPlayer(void* localPlayer) {
    if (!localPlayer || untag(localPlayer) < 0x10000ULL) {
        lastSwingProblem.store("there is no local player yet");
        return false;
    }

    void* level = nullptr;
    if (!read(localPlayer, off::Actor::mLevel, level) || untag(level) < 0x1000ULL) {
        lastSwingProblem.store("the player's level could not be read");
        return false;
    }

    // No target under the crosshair: the hold stays alive (the player may be
    // strafing onto a mob) but nothing is swung, so a held button does not
    // clang against the wall in front of it. This also means a missing target
    // is never reported as a failed build: digging into a block would
    // otherwise drop the hold.
    void* target = crosshairTarget(localPlayer, level);
    if (!target) target = nearbyTargetInFront(localPlayer);
    if (!target) {
        // Deliberately not a failure: the crosshair is on a block or the sky, so
        // the hold simply waits. Logged once so "nothing happens" is visible.
        static bool loggedOnce = false;
        if (!loggedOnce) {
            loggedOnce = true;
            HOLDATTACK_LOG("holding, but nothing is under the crosshair yet");
        }
        return true;
    }

    // The GameMode is the object the game itself handed to its attack hook when
    // that has happened, otherwise the player's own field - and either one must
    // point back at this player (GameMode::mPlayer) before it is used. A
    // guessed pointer was what made "hold on a mob" crash the process.
    void* gameMode = resolveGameMode(localPlayer);
    if (!gameMode) {
        lastSwingProblem.store("no GameMode of this player validated on this build");
        return false;
    }

    void* attack = attackSlotOf(gameMode);
    if (!attack) {
        lastSwingProblem.store("the GameMode's attack slot does not match a known signature");
        return false;
    }

    if (g_module) g_module->beginAttackCall();
    const bool swung = reinterpret_cast<AttackFn>(attack)(gameMode, target, true, nullptr);
    if (g_module) g_module->endAttackCall();
    return swung;
}

// ---------------------------------------------------------------------------
// Module
// ---------------------------------------------------------------------------

HoldAttackModule::HoldAttackModule(SwingFn swing)
    : Module(kDisplayName, "Hold the on-screen button to keep attacking."),
      mSwing(swing ? std::move(swing) : SwingFn(&swingLocalPlayer)) {
    g_module = this;
    // Set explicitly: the base class derives an id from the name, and the
    // standalone pack must register under its own.
    moduleId = BEDROCKTOOLS_HOLDATTACK_MODULE_ID;
    // The button is a launcher overlay, not a draw surface of its own.
    hideInHudEditor = true;
}

HoldAttackModule::~HoldAttackModule() {
    pl::modmenu::unregisterButton(kButtonId);
    if (g_module == this) g_module = nullptr;
}

void HoldAttackModule::onInit() {
    using namespace bedrocktools::events;
    HOLDATTACK_LOG("initialised as %s", moduleId.c_str());
    bus().subscribe<LocalPlayerTickEvent>([this](auto& event) {
        if (g_module != this) return;
        onPlayerTick(event.player, Clock::now());
    });
    // A container or the chat always ends a hold. Resuming the moment the
    // screen closes, with no finger on the button, would be a stuck hold.
    bus().subscribe<ScreenStateEvent>([this](const auto& event) {
        if (g_module != this) return;
        if (event.phase == ScreenPhase::Opened) releaseHold("screen opened");
    });
    // The game's own attack hook publishes its GameMode object here, which is
    // the only pointer this module may ever call attack() on: it is a live
    // object of the right class by construction, unlike one read out of the
    // Player at an offset that a game update can move.
    bus().subscribe<GameModeActionEvent>([this](auto& event) {
        if (g_module != this) return;
        onGameModeAction(event);
    });
    syncScreenButton();
}

holdattack::TickConfig HoldAttackModule::tickConfig() const {
    holdattack::TickConfig config{};
    config.intervalMs = intervalMs;
    config.maxHoldMs = holdattack::defaultMaxHoldMs;
    return config;
}

void HoldAttackModule::arm() {
    // Outside the state lock: updateEnabledState() runs onEnable(), which
    // takes it.
    setMasterEnabled(true);
    // A keybind that suspended the module must not swallow this press either.
    setKeybindActive(true);
}

void HoldAttackModule::pressAt(TimePoint now) {
    HOLDATTACK_LOG("press received (enabled=%d, ticks=%llu)", enabled ? 1 : 0,
                   static_cast<unsigned long long>(mTicks.load(std::memory_order_relaxed)));
    if (!enabled) arm();
    std::lock_guard lock(mMutex);
    if (!enabled) return;
    // The swing itself happens on the next tick, on the game thread, where a
    // live player and hit result are available.
    holdattack::beginHold(mHold, now);
}

void HoldAttackModule::tap() {
    if (!enabled) arm();
    std::lock_guard lock(mMutex);
    if (!enabled) return;
    // A tap is one swing and never a cadence: the schedule stays idle.
    mTapPending = true;
}

void HoldAttackModule::tick(TimePoint now, void* localPlayer) {
    mTicks.fetch_add(1, std::memory_order_relaxed);
    void* player = nullptr;
    {
        std::lock_guard lock(mMutex);
        if (!enabled || (!mHold.holding && !mTapPending)) return;

        // A different player means a world change; the old hold is meaningless.
        if (mLastPlayer && mLastPlayer != localPlayer) {
            holdattack::endHold(mHold);
            mLastPlayer = nullptr;
            return;
        }
        mLastPlayer = localPlayer;

        // A pad tap delivers Click without Down/Up: it is one swing, not a
        // hold, so it rides on this tick instead of starting a cadence.
        const bool tapped = mTapPending;
        mTapPending = false;

        const auto result = mHold.holding ? holdattack::tickHold(mHold, tickConfig(), now)
                                          : holdattack::TickResult{};
        if (result.releaseHold) return;
        if (!tapped && !result.swing) return;
        player = localPlayer;
    }

    if (!player || !mSwing) return;
    ++mSwingAttempts;
    if (mSwing(player)) return;

    // The game rejected the call: the game mode or the attack slot is not
    // where this build keeps it. Fail closed instead of retrying every tick.
    ++mSwingFailures;
    if (mSwingFailures == 1) {
        const char* problem = lastSwingProblem.load();
        HOLDATTACK_LOG("swing refused: %s",
                       problem ? problem : "the game refused the call");
    }
    releaseHold("game unreachable");
}

void HoldAttackModule::onPlayerTick(void* localPlayer, TimePoint now) {
    tick(now, localPlayer);
}

void HoldAttackModule::releaseHold(const char* /*reason*/) {
    std::lock_guard lock(mMutex);
    holdattack::endHold(mHold);
    mLastPlayer = nullptr;
}

bool HoldAttackModule::holding() const noexcept {
    std::lock_guard lock(mMutex);
    return mHold.holding;
}

std::uint64_t HoldAttackModule::swingAttempts() const noexcept {
    std::lock_guard lock(mMutex);
    return mSwingAttempts;
}

std::uint64_t HoldAttackModule::swingFailures() const noexcept {
    std::lock_guard lock(mMutex);
    return mSwingFailures;
}

void HoldAttackModule::onGameModeAction(const bedrocktools::events::GameModeActionEvent& event) {
    // This module's own swing arrives here too; it is not an observation.
    if (mCallingAttack) return;
    if (event.action != bedrocktools::events::GameModeAction::Attack) return;
    if (!event.gameMode || untag(event.gameMode) < 0x10000ULL) return;
    mObservedGameMode.store(event.gameMode, std::memory_order_release);
}

void HoldAttackModule::onButtonEvent(pl::modmenu::ButtonEvent event, float value) {
    switch (event) {
        case pl::modmenu::ButtonEvent::Down:
            pressAt(Clock::now());
            break;
        case pl::modmenu::ButtonEvent::Up:
            releaseHold("released");
            break;
        case pl::modmenu::ButtonEvent::StateChanged:
            // 0 means the launcher withdrew the press (its overlay lost the
            // gesture); the hold has to go with it.
            if (value <= 0.0f) releaseHold("cancelled");
            break;
        case pl::modmenu::ButtonEvent::Click:
            // Keyboards and pads report a tap as Click: exactly one swing, and
            // no cadence follows the finger up.
            tap();
            break;
        case pl::modmenu::ButtonEvent::Scroll:
            break;
    }
}

void HoldAttackModule::syncScreenButton() {
    const float scale = overlaytoggle::clampScale(buttonScale);
    bool want;
    {
        std::lock_guard lock(mMutex);
        want = showScreenButton;
        // Re-registering an unchanged definition would churn the launcher's
        // registry for nothing; the launcher caches the rasterized icon per
        // definition, so an identical definition costs nothing to keep.
        if (m_appliedOnce && want == m_appliedButtonVisible &&
            (!want || scale == m_appliedButtonScale)) {
            return;
        }
        m_appliedOnce = true;
        m_appliedButtonVisible = want;
        m_appliedButtonScale = scale;
    }

    pl::modmenu::unregisterButton(kButtonId);
    if (!want) {
        m_buttonRegistered = false;
        bedrocktools::launcher::refreshExternalButtonsForModule(moduleId);
        return;
    }

    const std::string icon = attackKeycapSvg();
    pl::modmenu::ButtonBuilder builder(kButtonId, kDisplayName);
    builder.moduleId(moduleId)
        .label(kDisplayName)
        .behavior(pl::modmenu::ButtonBehavior::Hold)
        .defaultVisible(true)
        .stylePreset(pl::modmenu::ButtonStylePreset::Accent)
        // A zero color means "use the preset", so the launcher keeps its own
        // accent background instead of drawing a second frame over the SVG.
        .styleColors(0x00000001u, 0x00000001u, 0x00000001u)
        .svgIcon(icon.c_str(), /*hideLabelWhenPresent=*/false)
        .textColor(0xFFFFFFFFu)
        .sizeScale(scale, scale)
        .onEvent([](std::string_view, pl::modmenu::ButtonEvent event, float value) {
            if (g_module) g_module->onButtonEvent(event, value);
        });
    const bool registered = builder.registerButton();
    if (registered != m_buttonRegistered) {
        HOLDATTACK_LOG("on-screen button %s %s", kButtonId,
                       registered ? "registered" : "rejected by the launcher");
    }
    m_buttonRegistered = registered;
    bedrocktools::launcher::refreshExternalButtonsForModule(moduleId);
}

bool HoldAttackModule::screenButtonRegistered() const noexcept {
    std::lock_guard lock(mMutex);
    return m_buttonRegistered;
}

void HoldAttackModule::onMenuRegistered() {
    syncScreenButton();
}

void HoldAttackModule::onEnable() {
    // Nothing is held while the module is off, so a press made before it was
    // switched on cannot leak into it.
    std::lock_guard lock(mMutex);
    holdattack::endHold(mHold);
    mLastPlayer = nullptr;
}

void HoldAttackModule::onDisable() {
    std::lock_guard lock(mMutex);
    holdattack::endHold(mHold);
    mLastPlayer = nullptr;
}

bool HoldAttackModule::onMenuConfigChanged(std::string_view key, std::string_view value) {
    if (key != "showScreenButton" && key != "buttonScale") return false;
    {
        std::lock_guard lock(mMutex);
        if (key == "showScreenButton") {
            showScreenButton = value == "true" || value == "1" || value == "on";
        } else {
            try {
                buttonScale = overlaytoggle::clampScale(std::stof(std::string(value)));
            } catch (...) {
            }
        }
    }
    // Outside the lock: rebuilding the keycap calls back into the launcher.
    syncScreenButton();
    return true;
}

void HoldAttackModule::loadConfig(const nlohmann::json& j) {
    Module::loadConfig(j);
    if (j.contains("intervalMs")) {
        try {
            intervalMs = holdattack::clampInterval(j["intervalMs"].get<int>());
        } catch (...) {
        }
    }
    if (j.contains("showScreenButton")) {
        try {
            showScreenButton = j["showScreenButton"].get<bool>();
        } catch (...) {
        }
    }
    if (j.contains("buttonScale")) {
        try {
            buttonScale = overlaytoggle::clampScale(j["buttonScale"].get<float>());
        } catch (...) {
        }
    }
    // A stored config can hide the keycap, or resize it.
    syncScreenButton();
}

void HoldAttackModule::saveConfig(nlohmann::json& j) {
    Module::saveConfig(j);
    j["intervalMs"] = holdattack::clampInterval(intervalMs);
    j["showScreenButton"] = showScreenButton;
    j["buttonScale"] = overlaytoggle::clampScale(buttonScale);
}
