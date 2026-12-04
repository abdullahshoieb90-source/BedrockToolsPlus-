// Host tests for the Hold Attack module.
//
// What is asserted is the behaviour a player would notice, none of which needs
// a game:
//   * the press a tap sends is one swing, and no swing follows it on its own;
//   * a held button repeats at the configured cadence, on the press and then
//     one interval apart, with no drift after a dropped swing;
//   * release, a launcher-cancelled press, a container/chat opening and the
//     module being switched off all stop the swinging at once;
//   * a press whose release never arrives is dropped after the safety window;
//   * the game rejecting the call (an unverified build) stops the hold instead
//     of retrying every tick;
//   * the GameMode the swing is issued on comes from the game's own attack hook,
//     never from an offset that a game update can move;
//   * the on-screen keycap is registered as a Hold button, follows the module's
//     settings, and can be hidden.
//
// Build:
//   g++ -std=c++20 -Wall -Wextra -I src -I include -I tests/fakepl
//       -I tests/fakejson tests/holdattack_test.cpp
//       src/core/events/Events.cpp src/launcher/ExternalButtonRefresh.cpp
//       -o /tmp/holdattack_test
//
// It is registered in scripts/run_tests.sh with those extra sources.

#include <cassert>
#include <chrono>
#include <cstdint>
#include <iostream>
#include <string>

#include "modules/misc/holdattack.hpp"

#include <bedrocktools/events/EventBus.hpp>
#include <bedrocktools/memory/Signatures.hpp>
#include <bedrocktools/events/ScreenStateEvent.hpp>

using holdattack::Clock;
using holdattack::TimePoint;

// The game's signature table is not part of a host build. The module only
// reaches it through the real swing path, which the tests replace with a spy.
namespace bedrocktools::memory {
std::uintptr_t resolve(bedrocktools::memory::SignatureId) { return 0; }
} // namespace bedrocktools::memory

namespace {

const TimePoint kStart = Clock::now();

TimePoint at(int ms) {
    return kStart + std::chrono::milliseconds(ms);
}

// Records every swing the module asks for, and reports success or the
// "this build cannot be reached" failure on demand.
struct SwingSpy {
    int count = 0;
    void* lastPlayer = nullptr;
    bool succeed = true;

    HoldAttackModule::SwingFn function() {
        return [this](void* player) {
            ++count;
            lastPlayer = player;
            return succeed;
        };
    }
};

int playerStorage = 0;
void* const kPlayer = &playerStorage;

void testTapSwingsOnceAndDoesNotRepeat() {
    SwingSpy spy;
    HoldAttackModule mod(spy.function());
    mod.setMasterEnabled(true);
    assert(mod.enabled);

    // Down alone must not swing: the swing happens on the game tick, where a
    // live player and hit result exist.
    mod.pressAt(at(0));
    assert(spy.count == 0);
    assert(mod.holding());

    mod.onPlayerTick(kPlayer, at(1));
    assert(spy.count == 1);

    // Releasing well inside the interval leaves exactly one swing behind.
    for (int ms = 5; ms < 200; ms += 5) mod.onPlayerTick(kPlayer, at(ms));
    assert(spy.count == 1);
    mod.releaseHold("released");
    assert(!mod.holding());
    for (int ms = 200; ms < 400; ms += 5) mod.onPlayerTick(kPlayer, at(ms));
    assert(spy.count == 1);

    // A pad/keyboard tap is its own single swing and never a cadence.
    mod.tap();
    for (int ms = 400; ms < 900; ms += 5) mod.onPlayerTick(kPlayer, at(ms));
    assert(spy.count == 2);
    std::cout << "[PASS] a tap swings once and never repeats\n";
}

void testHoldRepeatsAtTheConfiguredCadence() {
    SwingSpy spy;
    HoldAttackModule mod(spy.function());
    mod.setMasterEnabled(true);
    mod.intervalMs = 200;

    mod.pressAt(at(0));
    mod.onPlayerTick(kPlayer, at(10));
    assert(spy.count == 1);

    // Ticks arrive every 50 ms like the game's; the swings must land on the
    // cadence, not on every tick.
    mod.onPlayerTick(kPlayer, at(60));
    mod.onPlayerTick(kPlayer, at(110));
    mod.onPlayerTick(kPlayer, at(160));
    assert(spy.count == 1);
    mod.onPlayerTick(kPlayer, at(215));
    assert(spy.count == 2);
    mod.onPlayerTick(kPlayer, at(270));
    assert(spy.count == 2);
    mod.onPlayerTick(kPlayer, at(420));
    assert(spy.count == 3);

    // The cadence is measured from the last accepted swing, so a tick that
    // overshoots does not shift every later swing by the same amount.
    mod.onPlayerTick(kPlayer, at(625));
    assert(spy.count == 4);
    assert(mod.holding());
    std::cout << "[PASS] a held button repeats at the configured cadence\n";
}

void testReleaseCancelScreenAndDisableStopTheSwinging() {
    SwingSpy spy;
    HoldAttackModule mod(spy.function());
    mod.onInit();  // subscribes to the tick and the screen events
    mod.setMasterEnabled(true);
    mod.intervalMs = 100;

    // Launcher-cancelled press (StateChanged(0), as ExternalButtonOverlay
    // dispatches when its gesture is taken away).
    mod.pressAt(at(0));
    mod.onPlayerTick(kPlayer, at(1));
    assert(spy.count == 1);
    mod.onButtonEvent(pl::modmenu::ButtonEvent::StateChanged, 0.0f);
    assert(!mod.holding());
    for (int ms = 2; ms < 500; ms += 5) mod.onPlayerTick(kPlayer, at(ms));
    assert(spy.count == 1);

    // Up stops it as well.
    mod.pressAt(at(600));
    mod.onPlayerTick(kPlayer, at(601));
    assert(spy.count == 2);
    mod.onButtonEvent(pl::modmenu::ButtonEvent::Up, 0.0f);
    for (int ms = 602; ms < 1000; ms += 5) mod.onPlayerTick(kPlayer, at(ms));
    assert(spy.count == 2);

    // Opening a container or the chat drops the hold, so closing the screen
    // cannot resume swinging with no finger on the button.
    mod.pressAt(at(1100));
    mod.onPlayerTick(kPlayer, at(1101));
    assert(spy.count == 3);
    bedrocktools::events::ScreenStateEvent opened{
        bedrocktools::events::ScreenKind::Container,
        bedrocktools::events::ScreenPhase::Opened, nullptr};
    bedrocktools::events::bus().publish(opened);
    assert(!mod.holding());
    for (int ms = 1102; ms < 1600; ms += 5) mod.onPlayerTick(kPlayer, at(ms));
    assert(spy.count == 3);

    // Switching the module off drops a live hold and stops the cadence.
    mod.pressAt(at(1700));
    mod.onPlayerTick(kPlayer, at(1701));
    assert(spy.count == 4);
    mod.setMasterEnabled(false);
    assert(!mod.holding());
    for (int ms = 1801; ms < 2200; ms += 5) mod.onPlayerTick(kPlayer, at(ms));
    assert(spy.count == 4);
    std::cout << "[PASS] release, cancel, screens and disabling stop the swings\n";
}

void testPressingAnOffModuleArmsIt() {
    SwingSpy spy;
    HoldAttackModule mod(spy.function());
    // The module ships switched off, like every other module in the pack. A
    // press on its keycap is the request to use it, so it must not be a no-op.
    assert(!mod.enabled);

    mod.pressAt(at(0));
    assert(mod.enabled);
    assert(mod.masterEnabled);
    mod.onPlayerTick(kPlayer, at(1));
    assert(spy.count == 1);
    mod.releaseHold("released");

    // The same goes for a tap from a keyboard or a pad.
    mod.setMasterEnabled(false);
    assert(!mod.enabled);
    mod.tap();
    assert(mod.enabled);
    mod.onPlayerTick(kPlayer, at(100));
    assert(spy.count == 2);

    // Switching the module off still stops it: arming happens on a press, not
    // on every tick.
    mod.setMasterEnabled(false);
    assert(!mod.enabled);
    for (int ms = 200; ms < 600; ms += 5) mod.onPlayerTick(kPlayer, at(ms));
    assert(spy.count == 2);
    std::cout << "[PASS] pressing the keycap switches the module on\n";
}

void testStuckPressIsDropped() {
    SwingSpy spy;
    HoldAttackModule mod(spy.function());
    mod.setMasterEnabled(true);
    mod.intervalMs = 1000;

    // No Up ever arrives (the launcher swallowed it, or the overlay was torn
    // down mid-press). The safety window must end the hold.
    mod.pressAt(at(0));
    mod.onPlayerTick(kPlayer, at(1));
    assert(mod.holding());
    mod.onPlayerTick(kPlayer, at(29 * 1000));
    assert(mod.holding());
    mod.onPlayerTick(kPlayer, at(31 * 1000));
    assert(!mod.holding());

    const int countAfterDrop = spy.count;
    for (int ms = 31'100; ms < 40'000; ms += 500) mod.onPlayerTick(kPlayer, at(ms));
    assert(spy.count == countAfterDrop);
    std::cout << "[PASS] a press whose release never arrives is dropped\n";
}

void testRejectedSwingFailsClosed() {
    SwingSpy spy;
    spy.succeed = false;
    HoldAttackModule mod(spy.function());
    mod.setMasterEnabled(true);

    mod.pressAt(at(0));
    mod.onPlayerTick(kPlayer, at(1));
    // One attempt, then the hold is gone: retrying an unverified build every
    // tick would just flood the log.
    assert(spy.count == 1);
    assert(!mod.holding());
    assert(mod.swingFailures() == 1);
    for (int ms = 2; ms < 500; ms += 5) mod.onPlayerTick(kPlayer, at(ms));
    assert(spy.count == 1);
    std::cout << "[PASS] a rejected swing ends the hold instead of retrying\n";
}

void testButtonDefinitionAndConfig() {
    auto& registry = pl::modmenu::fakeButtons();
    registry.reset();

    SwingSpy spy;
    HoldAttackModule mod(spy.function());
    // The module ships in its own HoldAttack.levipack, so it registers under
    // its own namespace rather than BedrockToolsPlus's.
#if defined(BEDROCKTOOLS_HOLDATTACK_ONLY)
    assert(mod.moduleId == "holdattack.Hold Attack");
#else
    assert(mod.moduleId == "bedrocktoolsplus.Hold Attack");
#endif
    mod.onInit();

    const auto* button = registry.find("bedrocktoolsplus.HoldAttack.Button1");
    assert(button != nullptr);
    assert(button->moduleId == mod.moduleId);
    assert(button->label == "Hold Attack");
    // A Hold button is what delivers the Down/Up pair the module needs.
    assert(button->behavior == pl::modmenu::ButtonBehavior::Hold);
    assert(button->icon.find("<svg") != std::string::npos);
    assert(mod.screenButtonRegistered());

    // Re-applying unchanged settings does not churn the launcher's registry.
    const int registered = registry.registerCount["bedrocktoolsplus.HoldAttack.Button1"];
    mod.syncScreenButton();
    mod.syncScreenButton();
    assert(registry.registerCount["bedrocktoolsplus.HoldAttack.Button1"] == registered);

    // Replaying a real press/release through the button reaches the module.
    mod.setMasterEnabled(true);
    mod.intervalMs = 100;
    assert(registry.fire("bedrocktoolsplus.HoldAttack.Button1",
                         pl::modmenu::ButtonEvent::Down));
    assert(mod.holding());
    mod.onPlayerTick(kPlayer, Clock::now());
    assert(spy.count == 1);
    assert(registry.fire("bedrocktoolsplus.HoldAttack.Button1",
                         pl::modmenu::ButtonEvent::Up));
    assert(!mod.holding());

    // Hiding the button unregisters it; a stored config brings it back.
    assert(mod.onMenuConfigChanged("showScreenButton", "false"));
    assert(!registry.has("bedrocktoolsplus.HoldAttack.Button1"));
    assert(!mod.screenButtonRegistered());

    nlohmann::json saved;
    mod.saveConfig(saved);
    assert(saved.contains("showScreenButton"));
    assert(saved["showScreenButton"].get<bool>() == false);
    assert(saved.contains("intervalMs"));

    saved["showScreenButton"] = true;
    HoldAttackModule restored(spy.function());
    restored.loadConfig(saved);
    assert(registry.has("bedrocktoolsplus.HoldAttack.Button1"));

    // The interval slider is clamped to the supported range.
    nlohmann::json bad;
    bad["intervalMs"] = 5;
    restored.loadConfig(bad);
    assert(restored.intervalMs == holdattack::minIntervalMs);
    bad["intervalMs"] = 5000;
    restored.loadConfig(bad);
    assert(restored.intervalMs == holdattack::maxIntervalMs);

    registry.reset();
    std::cout << "[PASS] the keycap is a Hold button and follows the settings\n";
}

void testStandaloneModuleId() {
    // The pack's entry library is built with BEDROCKTOOLS_HOLDATTACK_ONLY, and
    // that build must not use the main pack's namespace: the launcher keys
    // modules, their configs and their overlay buttons by this id.
#if defined(BEDROCKTOOLS_HOLDATTACK_ONLY)
    const std::string expected = "holdattack.Hold Attack";
#else
    const std::string expected = "bedrocktoolsplus.Hold Attack";
#endif
    SwingSpy spy;
    HoldAttackModule mod(spy.function());
    assert(mod.moduleId == expected);
    std::cout << "[PASS] the module id matches the pack it is built into\n";
}

void testGameModeIsObservedNotGuessed() {
    // The crash this guards against: the module used to read the GameMode
    // pointer out of the Player at a hard-coded offset and call attack() on it.
    // On a build where that field moved, the pointer was garbage and attacking
    // a mob took the process down. Now the only GameMode the module will use is
    // the one the game itself hands to its attack hook.
    SwingSpy spy;
    HoldAttackModule mod(spy.function());
    mod.onInit();

    // Nothing observed yet: a press must not swing.
    assert(mod.observedGameMode() == nullptr);

    // A non-attack action is not an observation.
    bedrocktools::events::GameModeActionEvent destroy(
        bedrocktools::events::GameModeType::SurvivalMode,
        bedrocktools::events::GameModeAction::StartDestroyBlock, reinterpret_cast<void*>(0x10000));
    mod.onGameModeAction(destroy);
    assert(mod.observedGameMode() == nullptr);

    // The game's own attack hands over the object.
    void* gameMode = reinterpret_cast<void*>(0x20000);
    bedrocktools::events::GameModeActionEvent attack(
        bedrocktools::events::GameModeType::SurvivalMode,
        bedrocktools::events::GameModeAction::Attack, gameMode);
    mod.onGameModeAction(attack);
    assert(mod.observedGameMode() == gameMode);

    // While this module is the caller, the event it caused is not a fresh
    // observation (that would let it re-learn a pointer it just used).
    mod.beginAttackCall();
    bedrocktools::events::GameModeActionEvent echo(
        bedrocktools::events::GameModeType::SurvivalMode,
        bedrocktools::events::GameModeAction::Attack, reinterpret_cast<void*>(0x30000));
    mod.onGameModeAction(echo);
    assert(mod.observedGameMode() == gameMode);
    mod.endAttackCall();

    std::cout << "[PASS] the GameMode comes from the game's own attack hook\n";
}

void testIntervalClamp() {
    assert(holdattack::clampInterval(0) == holdattack::minIntervalMs);
    assert(holdattack::clampInterval(-40) == holdattack::minIntervalMs);
    assert(holdattack::clampInterval(250) == 250);
    assert(holdattack::clampInterval(99999) == holdattack::maxIntervalMs);
    std::cout << "[PASS] the repeat interval is clamped\n";
}

} // namespace

int main() {
    testIntervalClamp();
    testGameModeIsObservedNotGuessed();
    testStandaloneModuleId();
    testTapSwingsOnceAndDoesNotRepeat();
    testHoldRepeatsAtTheConfiguredCadence();
    testReleaseCancelScreenAndDisableStopTheSwinging();
    testPressingAnOffModuleArmsIt();
    testStuckPressIsDropped();
    testRejectedSwingFailsClosed();
    testButtonDefinitionAndConfig();
    std::cout << "holdattack_test passed\n";
    return 0;
}
