#include "clicklimiter.hpp"

#include "core/memory/Hooks.hpp"

#include <bedrocktools/events/AttackEvent.hpp>
#include <bedrocktools/events/EventBus.hpp>
#include <bedrocktools/memory/Signatures.hpp>

#include <chrono>
#include <cstdint>

ClickLimiterModule* g_clickLimiter = nullptr;

namespace {

using namespace bedrocktools::events;
using bedrocktools::memory::SignatureId;

// Milliseconds since the first call, from a monotonic clock. steady_clock's
// epoch is unspecified, so anchoring it here keeps the numbers small and their
// meaning obvious. Function-local statics are initialised thread-safely, and
// the first call happens on the game thread long after startup.
std::uint64_t monotonicMs() {
    static const auto epoch = std::chrono::steady_clock::now();
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                             std::chrono::steady_clock::now() - epoch)
                             .count();
    return elapsed > 0 ? static_cast<std::uint64_t>(elapsed) : 0u;
}

// Seeds the jitter generator from something that differs per process and per
// module instance, so two packs loaded side by side never share a sequence and
// a restart does not replay the previous session's gaps.
std::uint32_t jitterSeed() {
    const auto ticks = std::chrono::steady_clock::now().time_since_epoch().count();
    auto mixed = static_cast<std::uint32_t>(static_cast<std::uint64_t>(ticks) ^
                                            (static_cast<std::uint64_t>(ticks) >> 32));
    const auto address = reinterpret_cast<std::uintptr_t>(&ticks);
    mixed ^= static_cast<std::uint32_t>(address >> 4);
    return mixed != 0 ? mixed : 0x9E3779B9u;
}

// Maps a request onto the budget it charges.
//
// StartBuildBlock shares the Use budget: on the client, placing a block is the
// same physical click as using an item (a use-on that may nest a build), and
// GameModeActionScope only ever vetoes the outermost call of a click, so a
// placement is charged exactly once no matter which of the two entry points the
// game happened to reach first.
clicklimiter::Action actionFor(InteractionRequest kind) {
    switch (kind) {
        case InteractionRequest::StartDestroyBlock:
            return clicklimiter::Action::Break;
        case InteractionRequest::ContinueDestroyBlock:
            return clicklimiter::Action::HoldBreak;
        case InteractionRequest::UseItem:
        case InteractionRequest::UseItemAsAttack:
        case InteractionRequest::UseItemOn:
        case InteractionRequest::Interact:
        case InteractionRequest::StartBuildBlock:
            return clicklimiter::Action::Use;
    }
    return clicklimiter::Action::Use;
}

// ---------------------------------------------------------------------------
// Hold-to-mine repeat.
//
// This is the one click the existing interaction hooks cannot see: the game
// calls the destroy repeat itself once per tick while the target is held, so no
// amount of per-tap vetoing paces it. It is reached through an RTTI vtable slot
// rather than a byte pattern, which keeps it working across a rebuild - but the
// slot has to have been read off that build, so both entries ship inert and
// resolve() returns 0 until then (see Signatures.cpp).
// ---------------------------------------------------------------------------

using ContinueDestroyBlockFn = bool (*)(void*, const void*, std::uint8_t, bool*);

ContinueDestroyBlockFn gameModeContinueOriginal = nullptr;
ContinueDestroyBlockFn survivalModeContinueOriginal = nullptr;
bedrocktools::hooks::Handle gameModeContinueHook = nullptr;
bedrocktools::hooks::Handle survivalModeContinueHook = nullptr;

bool continueDestroyDetour(GameModeType modeKind, void* gameMode, const void* position,
                           std::uint8_t face, bool* destroyed,
                           ContinueDestroyBlockFn original) {
    InteractionRequestEvent event{modeKind, InteractionRequest::ContinueDestroyBlock, gameMode,
                                  position};
    bus().publish(event);
    if (event.cancelled()) {
        // Report "nothing broke" instead of leaving the caller's out-parameter
        // untouched; the game reads it to decide whether to keep mining.
        if (destroyed) *destroyed = false;
        return false;
    }
    return original ? original(gameMode, position, face, destroyed) : false;
}

bool gameModeContinueDestroyDetour(void* gameMode, const void* position, std::uint8_t face,
                                   bool* destroyed) {
    return continueDestroyDetour(GameModeType::GameMode, gameMode, position, face, destroyed,
                                 gameModeContinueOriginal);
}

bool survivalModeContinueDestroyDetour(void* gameMode, const void* position, std::uint8_t face,
                                       bool* destroyed) {
    return continueDestroyDetour(GameModeType::SurvivalMode, gameMode, position, face, destroyed,
                                 survivalModeContinueOriginal);
}

} // namespace

ClickLimiterModule::ClickLimiterModule()
    : Module("Click Limiter",
             "Cap how many clicks per second reach the game, with a separate budget for "
             "attacking, using and breaking."),
      mPackedSettings(clicklimiter::pack(clicklimiter::Settings{})),
      mRandom(jitterSeed()) {
    g_clickLimiter = this;
    showInMenu = true;
    // The module only vetoes interactions; it draws nothing, so there is no
    // surface for the HUD editor to position.
    hideInHudEditor = true;
}

ClickLimiterModule::~ClickLimiterModule() {
    // The inline hooks are left installed on purpose. Unhooking from a
    // destructor means racing the game thread, which may be sitting inside the
    // detour at that exact moment; a module lives for the whole process, so
    // there is nothing to gain from it.
    if (g_clickLimiter == this) g_clickLimiter = nullptr;
}

ClickLimiterModule* ClickLimiterModule::instance() {
    return g_clickLimiter;
}

void ClickLimiterModule::onInit() {
    // First priority on both: the veto has to be decided before any observer
    // reacts to the click, so a dropped attack cannot still trigger a hit sound
    // or a damage ring in a module that does not check cancelled() itself.
    bedrocktools::events::bus().subscribe<AttackEvent>(
        [](auto& event) {
            if (g_clickLimiter && !g_clickLimiter->allowAttack()) event.cancel();
        },
        EventPriority::First);

    bedrocktools::events::bus().subscribe<InteractionRequestEvent>(
        [](auto& event) {
            if (g_clickLimiter && !g_clickLimiter->allowInteraction(event.kind)) event.cancel();
        },
        EventPriority::First);

    installHoldBreakHooks();
}

void ClickLimiterModule::onEnable() {
    // Drop any gap scheduled before the module was switched on, so re-enabling
    // never costs the player their first click.
    mLimiter.reset();
}

void ClickLimiterModule::onDisable() {
    mLimiter.reset();
}

void ClickLimiterModule::installHoldBreakHooks() {
    if (mHoldBreakHooked) return;

    const auto gameModeAddress =
        bedrocktools::memory::resolve(SignatureId::GameModeContinueDestroyBlock);
    if (gameModeAddress && !gameModeContinueHook) {
        gameModeContinueHook = bedrocktools::hooks::install(
            reinterpret_cast<void*>(gameModeAddress),
            reinterpret_cast<void*>(&gameModeContinueDestroyDetour),
            reinterpret_cast<void**>(&gameModeContinueOriginal));
    }

    const auto survivalAddress =
        bedrocktools::memory::resolve(SignatureId::SurvivalModeContinueDestroyBlock);
    // SurvivalMode may well inherit the repeat instead of overriding it, in
    // which case both ids resolve to one address. Hooking that address twice
    // would chain two detours over the same instructions, so the second is
    // skipped and the first one keeps covering both.
    if (survivalAddress && survivalAddress != gameModeAddress && !survivalModeContinueHook) {
        survivalModeContinueHook = bedrocktools::hooks::install(
            reinterpret_cast<void*>(survivalAddress),
            reinterpret_cast<void*>(&survivalModeContinueDestroyDetour),
            reinterpret_cast<void**>(&survivalModeContinueOriginal));
    }

    mHoldBreakHooked = gameModeContinueHook != nullptr || survivalModeContinueHook != nullptr;
}

clicklimiter::Settings ClickLimiterModule::settings() const noexcept {
    return clicklimiter::unpack(mPackedSettings.load(std::memory_order_relaxed));
}

void ClickLimiterModule::applySettings(const clicklimiter::Settings& settings) {
    mPackedSettings.store(clicklimiter::pack(settings), std::memory_order_relaxed);
}

bool ClickLimiterModule::admit(clicklimiter::Action action) {
    return mLimiter.admit(action, monotonicMs(), settings(), mRandom.next());
}

bool ClickLimiterModule::allowAttack() {
    if (!enabled) return true;
    return admit(clicklimiter::Action::Attack);
}

bool ClickLimiterModule::allowInteraction(InteractionRequest kind) {
    if (!enabled) return true;
    return admit(actionFor(kind));
}

void ClickLimiterModule::loadConfig(const nlohmann::json& j) {
    Module::loadConfig(j);

    // Start from the live values so a config written by an older build, which
    // has none of these keys yet, cannot reset a setting it never mentioned.
    clicklimiter::Settings next = settings();

    // The keys are deliberately short ("attack", "attackCps"): the launcher
    // nests a setting under the toggle whose key is a prefix of its own, so
    // these names put each CPS slider inside its category with no explicit
    // mapping. "holdBreakCps" is the exception and is mapped by hand in
    // src/launcher/ModuleMenu.cpp.
    if (j.contains("attack") && j["attack"].is_boolean())
        next.attackLimit = j["attack"].get<bool>();
    if (j.contains("attackCps") && j["attackCps"].is_number_integer())
        next.attackCps = j["attackCps"].get<int>();

    if (j.contains("use") && j["use"].is_boolean())
        next.useLimit = j["use"].get<bool>();
    if (j.contains("useCps") && j["useCps"].is_number_integer())
        next.useCps = j["useCps"].get<int>();

    if (j.contains("break") && j["break"].is_boolean())
        next.breakLimit = j["break"].get<bool>();
    if (j.contains("breakCps") && j["breakCps"].is_number_integer())
        next.breakCps = j["breakCps"].get<int>();
    if (j.contains("holdBreakCps") && j["holdBreakCps"].is_number_integer())
        next.holdBreakCps = j["holdBreakCps"].get<int>();

    if (j.contains("jitterPercent") && j["jitterPercent"].is_number_integer())
        next.jitterPercent = j["jitterPercent"].get<int>();

    applySettings(next);
}

void ClickLimiterModule::saveConfig(nlohmann::json& j) {
    Module::saveConfig(j);

    const clicklimiter::Settings s = settings();
    j["attack"] = s.attackLimit;
    j["attackCps"] = s.attackCps;
    j["use"] = s.useLimit;
    j["useCps"] = s.useCps;
    j["break"] = s.breakLimit;
    j["breakCps"] = s.breakCps;
    j["holdBreakCps"] = s.holdBreakCps;
    j["jitterPercent"] = s.jitterPercent;
}
