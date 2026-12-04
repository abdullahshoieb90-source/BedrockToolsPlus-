#include "holdattack.hpp"

#include "overlay_toggle_button.hpp"

#include "launcher/ExternalButtonRefresh.hpp"
#include <bedrocktools/events/EventBus.hpp>
#include <bedrocktools/events/LocalPlayerTickEvent.hpp>
#include <bedrocktools/events/ScreenStateEvent.hpp>
#include <bedrocktools/memory/Signatures.hpp>
#include <bedrocktools/sdk/Offsets.hpp>
#include <bedrocktools/sdk/SafeMemory.hpp>

#include <atomic>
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

// The GameMode object the game itself handed to its attack hook. Remembered so
// it survives a Player layout change: it is a live object of the right class by
// construction, unlike one read out of the Player at an offset.
std::atomic<std::uintptr_t> vettedGameMode{0};

using AttackFn = bool (*)(void* gameMode, void* target, bool playPredictiveSound,
                          const void* hitPosition);

HoldAttackModule* g_module = nullptr;

// The Player fields the game-mode pointer has ever lived at. They are only a
// sanity check on a pointer the game already handed us: nothing is ever read
// through an offset and then called.
constexpr std::size_t kGameModeOffsets[] = {
    off::Player::mGameMode,
    off::Player::mGameModeLegacy,
    off::Player::mGameModeAlt,
};

// True when `gameMode` is the object the game's own attack hook received, or
// when the player's GameMode field still points at it.
bool gameModeBelongsTo(void* player, void* gameMode) noexcept {
    const auto address = untag(gameMode);
    if (address == 0) return false;
    if (address == vettedGameMode.load(std::memory_order_relaxed)) return true;
    if (!player) return false;
    for (const auto offset : kGameModeOffsets) {
        void* candidate = nullptr;
        if (read(player, offset, candidate) && untag(candidate) == address) {
            vettedGameMode.store(address, std::memory_order_relaxed);
            return true;
        }
    }
    return false;
}

// The attack routine of the object, but only if `gameMode` is trusted and its
// slot still holds game code that agrees with the resolved signature.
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
    if (!levelGetHitResult || !hitResultGetEntity) return nullptr;

    void* hit = levelGetHitResult(level);
    if (!hit || untag(hit) < 0x1000ULL) return nullptr;

    int type = -1;
    if (!read(hit, off::HitResult::mType, type) || type != off::HitResult::TypeEntity) {
        return nullptr;
    }

    void* entity = hitResultGetEntity(hit);
    const auto address = untag(entity);
    if (address < 0x10000ULL || address % 8 != 0 || address == untag(player)) return nullptr;

    // A live actor of this very level. Anything else is a stale or bogus
    // pointer and is refused.
    void* entityLevel = nullptr;
    if (!read(entity, off::Actor::mLevel, entityLevel) || untag(entityLevel) != untag(level)) {
        return nullptr;
    }

    return entity;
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
    if (!localPlayer || untag(localPlayer) < 0x10000ULL) return false;

    void* level = nullptr;
    if (!read(localPlayer, off::Actor::mLevel, level) || untag(level) < 0x1000ULL) {
        return false;
    }

    // No target under the crosshair: the hold stays alive (the player may be
    // strafing onto a mob) but nothing is swung, so a held button does not
    // clang against the wall in front of it. This also means a missing target
    // is never reported as a failed build: digging into a block would
    // otherwise drop the hold.
    void* target = crosshairTarget(localPlayer, level);
    if (!target) return true;

    // The GameMode comes from the game and nowhere else: the object it handed
    // to its own attack hook. Guessing it from a Player offset was what made
    // "hold on a mob" crash the process.
    void* gameMode = g_module ? g_module->observedGameMode() : nullptr;
    // Not knowing the GameMode yet is not a broken build, so the hold lives on
    // and the swing simply waits: the normal attack button teaches the module
    // the pointer on its very next use.
    if (!gameMode || !gameModeBelongsTo(localPlayer, gameMode)) return true;

    void* attack = attackSlotOf(gameMode);
    if (!attack) return false;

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
    HOLDATTACK_LOG("press received (enabled=%d)", enabled ? 1 : 0);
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
        HOLDATTACK_LOG("the game's attack slot did not validate on this build; "
                       "the hold was dropped");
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
    vettedGameMode.store(untag(event.gameMode), std::memory_order_release);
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
