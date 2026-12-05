// Unit tests for the Click Limiter module wiring.
//
// Drives the production module through the real event bus and asserts the
// contract the game relies on:
//   * a vetoed click is observable as a cancelled event, and an unvetoed one is
//     not - the detours in GameHooks.cpp branch on exactly that
//   * each interaction lands in the right budget (destroy -> Break, place and
//     build -> Use, hold repeat -> Hold Break), so one kind of click cannot
//     starve another
//   * a disabled module never vetoes anything
//   * the settings survive a config round trip, including a CPS value whose
//     category toggle is off
//   * the hold-to-mine hooks stay unarmed while their SignatureIds are inert,
//     which is the shipping state on every build
//
// The preloader hook API comes from tests/clicklimiter_fakepl, which counts
// installs per address; the JSON surface from tests/fakejson. bus() is linked
// from src/core/events/Events.cpp. Build and run standalone with:
//
//     g++ -std=c++20 -I include -I src -I tests/clicklimiter_fakepl
//         -I tests/fakejson tests/clicklimiter_test.cpp
//         src/core/events/Events.cpp -pthread -o /tmp/clicklimiter_test
//     /tmp/clicklimiter_test

#include <bedrocktools/memory/Signatures.hpp>

#include <cstdint>

// ---------------------------------------------------------------------------
// SDK stubs. Declared before the module is included so the module's calls bind
// to these. Single translation unit, so plain namespace-scope variables are
// reachable from main() below.
// ---------------------------------------------------------------------------

namespace bedrocktools::memory {

// Only the two Click Limiter ids are ever asked for; everything else resolves
// to 0 exactly as it does for a pattern that is not in the running build.
std::uintptr_t g_gameModeContinue = 0;
std::uintptr_t g_survivalModeContinue = 0;

std::uintptr_t resolve(SignatureId id) {
    switch (id) {
        case SignatureId::GameModeContinueDestroyBlock: return g_gameModeContinue;
        case SignatureId::SurvivalModeContinueDestroyBlock: return g_survivalModeContinue;
        default: return 0;
    }
}

} // namespace bedrocktools::memory

// The module under test, included directly so its anonymous-namespace detours
// and hook handles are reachable from the assertions below.
#include "modules/misc/clicklimiter.cpp"

#include <bedrocktools/events/EventBus.hpp>

#include <chrono>
#include <cstdio>
#include <thread>

namespace {

using namespace bedrocktools::events;

int g_failures = 0;

void check(bool condition, const char* what) {
    if (condition) std::printf("  ok   %s\n", what);
    else { std::printf("  FAIL %s\n", what); ++g_failures; }
}

void* const kFakeGameMode = reinterpret_cast<void*>(0x1234);

// Publishes one attack and reports whether the limiter vetoed it.
bool attackVetoed() {
    AttackEvent event{AttackKind::SurvivalMode, kFakeGameMode, nullptr, nullptr, nullptr};
    bus().publish(event);
    return event.cancelled();
}

// Publishes one interaction request and reports whether it was vetoed.
bool requestVetoed(InteractionRequest kind) {
    InteractionRequestEvent event{GameModeType::SurvivalMode, kind, kFakeGameMode, nullptr};
    bus().publish(event);
    return event.cancelled();
}

// Long enough for a 20 CPS gap (50 ms) to have elapsed, whatever the host's
// timer granularity.
void waitForGap() {
    std::this_thread::sleep_for(std::chrono::milliseconds(80));
}

} // namespace

int main() {
    std::printf("Click Limiter module\n");

    // ------------------------------------------------------------------
    // Phase 1: every bus-driven assertion, on one module instance. Later
    // phases construct more instances, whose subscriptions would otherwise
    // vote on these same events as well.
    // ------------------------------------------------------------------
    {
        ClickLimiterModule module;
        check(module.moduleId == "bedrocktoolsplus.Click Limiter",
              "the module id follows the pack");
        check(module.hideInHudEditor,
              "it draws nothing, so it stays out of the HUD editor");
        check(ClickLimiterModule::instance() == &module, "the instance pointer is published");
        check(!module.enabled, "the module ships disabled");

        // Shipping defaults, before any config is loaded.
        nlohmann::json saved;
        module.saveConfig(saved);
        check(saved.contains("attack") && saved.contains("attackCps"), "attack settings are emitted");
        check(saved.contains("use") && saved.contains("useCps"), "use settings are emitted");
        check(saved.contains("break") && saved.contains("breakCps"), "break settings are emitted");
        check(saved.contains("holdBreakCps"), "the hold-mining rate is emitted");
        check(saved.contains("jitterPercent"), "jitter is emitted");

        const clicklimiter::Settings defaults = module.settings();
        check(defaults.attackLimit && defaults.useLimit && defaults.breakLimit,
              "all three categories are on by default");
        check(defaults.holdBreakCps == clicklimiter::kVanillaHoldBreakCps,
              "hold mining defaults to the tick rate, so it changes nothing");

        module.onInit();
        check(!module.holdBreakHooked(),
              "the hold-to-mine hooks stay unarmed while their SignatureIds are inert");
        check(clicklimiterhook::installs().empty(), "and no hook was installed at all");

        // A disabled module must be completely transparent. This is what makes
        // it safe to leave the event subscriptions in place on every build.
        check(!attackVetoed(), "a disabled module never vetoes an attack");
        check(!requestVetoed(InteractionRequest::UseItemOn), "nor a placement");
        check(!requestVetoed(InteractionRequest::StartDestroyBlock), "nor a block break");

        module.setMasterEnabled(true);
        check(module.enabled, "the master switch enables it");

        // Exact 50 ms gaps and no jitter, so the waits below are unambiguous.
        nlohmann::json config;
        module.saveConfig(config);
        config["attackCps"] = 20;
        config["useCps"] = 20;
        config["breakCps"] = 20;
        config["holdBreakCps"] = 20;
        config["jitterPercent"] = 0;
        module.loadConfig(config);
        check(module.settings().attackCps == 20, "the config reaches the game-thread snapshot");

        // One click per budget passes; a second one in the same millisecond is
        // vetoed. Four budgets, so four passes and four refusals.
        check(!attackVetoed(), "the first attack passes");
        check(!requestVetoed(InteractionRequest::UseItemOn), "the first placement passes");
        check(!requestVetoed(InteractionRequest::StartDestroyBlock), "the first break passes");
        check(!requestVetoed(InteractionRequest::ContinueDestroyBlock),
              "the hold repeat has a budget of its own");

        check(attackVetoed(), "an immediate second attack is vetoed");
        check(requestVetoed(InteractionRequest::StartDestroyBlock), "and so is a second break");
        check(requestVetoed(InteractionRequest::ContinueDestroyBlock),
              "and so is a second hold repeat");

        // Every use-shaped request shares the one Use budget already spent.
        check(requestVetoed(InteractionRequest::UseItemOn), "a second placement is vetoed");
        check(requestVetoed(InteractionRequest::UseItem), "using an item shares the Use budget");
        check(requestVetoed(InteractionRequest::UseItemAsAttack), "and so does use-as-attack");
        check(requestVetoed(InteractionRequest::Interact), "and so does touching an entity");
        check(requestVetoed(InteractionRequest::StartBuildBlock), "and so does building");

        // Once the gap has elapsed the same clicks pass again.
        waitForGap();
        check(!attackVetoed(), "an attack passes again after the gap");
        check(!requestVetoed(InteractionRequest::UseItemOn), "and so does a placement");

        // Turning a category off makes it transparent while the others keep
        // limiting.
        waitForGap();
        nlohmann::json relaxed;
        module.saveConfig(relaxed);
        relaxed["attack"] = false;
        module.loadConfig(relaxed);
        check(!attackVetoed() && !attackVetoed() && !attackVetoed(),
              "with Attack off, attacks are never vetoed");
        check(!requestVetoed(InteractionRequest::UseItemOn), "Use still admits its first click");
        check(requestVetoed(InteractionRequest::UseItemOn), "and still vetoes its second");

        // The CPS value must survive the toggle round trip, or switching a
        // category back on would silently reset the rate the player chose.
        nlohmann::json persisted;
        module.saveConfig(persisted);
        check(persisted["attack"].get<bool>() == false, "the disabled category persists as off");
        check(persisted["attackCps"].get<int>() == 20,
              "and still persists its configured CPS");
        nlohmann::json restored = persisted;
        restored["attack"] = true;
        module.loadConfig(restored);
        check(module.settings().attackCps == 20, "re-enabling restores that same CPS");

        // Re-enabling must not inherit a gap scheduled while it was off.
        module.onDisable();
        module.onEnable();
        check(!attackVetoed(), "a freshly enabled limiter admits the first click");

        // A config that predates some of these keys cannot reset them.
        nlohmann::json legacy;
        module.saveConfig(legacy);
        legacy["attackCps"] = 7;
        legacy.erase("useCps");
        legacy.erase("jitterPercent");
        module.loadConfig(legacy);
        check(module.settings().attackCps == 7, "a key that is present is applied");
        check(module.settings().useCps == 20, "a key that is absent keeps its current value");
        check(module.settings().jitterPercent == 0, "and so does jitter");

        module.setMasterEnabled(false);
    }

    // ------------------------------------------------------------------
    // Phase 2: arming the hold-to-mine hooks. The hook handles are process
    // globals (the detours are free functions, as in GameHooks.cpp), so this
    // path can only be exercised once per run. It is done with both ids
    // resolving to ONE address, which asserts the arming and the double-hook
    // guard in the same breath.
    // ------------------------------------------------------------------
    {
        auto* const shared = reinterpret_cast<void*>(0xC0FFEE);
        bedrocktools::memory::g_gameModeContinue = reinterpret_cast<std::uintptr_t>(shared);
        bedrocktools::memory::g_survivalModeContinue = reinterpret_cast<std::uintptr_t>(shared);

        ClickLimiterModule module;
        module.onInit();

        check(module.holdBreakHooked(), "the hooks arm once the SignatureIds resolve");
        check(clicklimiterhook::installs()[shared] == 1,
              "one address shared by both ids is hooked exactly once");
        check(clicklimiterhook::installs().size() == 1, "and nothing else was hooked");
    }

    std::printf("\n");
    if (g_failures == 0) {
        std::printf("click limiter module: all checks passed\n");
        return 0;
    }
    std::printf("click limiter module: %d check(s) FAILED\n", g_failures);
    return 1;
}
