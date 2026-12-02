#include "modules/misc/autofishing_logic.hpp"

#include <cassert>
#include <iostream>

using namespace autofishing;

int main() {
    Controller c;
    Observation o{1000, true, true, true, true, HookState::Owned, 42};
    auto bad = o;
    bad.inputPathVerified = false;
    assert(!c.arm(bad));
    bad = o; bad.hook = HookState::Unknown;
    assert(!c.arm(bad));
    bad = o; bad.hookId = 0;
    assert(!c.arm(bad));
    assert(c.arm(o));
    c.onBite(o, 100, c.epoch(), o.nowMs);
    assert(c.phase() == Phase::Waiting);
    const auto oldEpoch = c.epoch();
    assert(c.arm(o)); // An old queued event must not arm the new session.
    assert(c.epoch() != oldEpoch);
    c.onBite(o, 42, oldEpoch, o.nowMs);
    assert(c.phase() == Phase::Waiting);
    c.onBite(o, 42, c.epoch(), o.nowMs);
    assert(c.phase() == Phase::ReelDelay);
    o.nowMs = 1149; assert(c.tick(o) == Action::None);
    o.nowMs = 1150; assert(c.tick(o) == Action::Reel);
    assert(c.tick(o) == Action::None);
    o.nowMs = 1200; o.hook = HookState::Absent; o.hookId = 0;
    assert(c.tick(o) == Action::None && c.phase() == Phase::RecastDelay);
    o.nowMs = 1699; assert(c.tick(o) == Action::None);
    o.nowMs = 1700; assert(c.tick(o) == Action::Cast);
    assert(c.tick(o) == Action::None);
    const auto beforeRecast = c.epoch();
    o.nowMs = 1800; o.hook = HookState::Owned; o.hookId = 43;
    assert(c.tick(o) == Action::None && c.phase() == Phase::Waiting);
    assert(c.epoch() != beforeRecast);
    c.onBite(o, 43, beforeRecast, o.nowMs); assert(c.phase() == Phase::Waiting);
    c.onBite(o, 42, c.epoch(), o.nowMs); assert(c.phase() == Phase::Waiting);
    c.onBite(o, 43, c.epoch(), o.nowMs); assert(c.phase() == Phase::ReelDelay);
    o.rodVerified = false; assert(c.tick(o) == Action::None && c.phase() == Phase::Off);

    o = {1000, true, true, true, true, HookState::Owned, 42};
    assert(c.arm(o)); c.onBite(o, 42, c.epoch(), o.nowMs);
    o.nowMs = 1150; assert(c.tick(o) == Action::Reel);
    o.nowMs = 6150; assert(c.tick(o) == Action::None && c.phase() == Phase::Off);
    o.nowMs = 1000; assert(c.arm(o));
    o.hook = HookState::Other; assert(c.tick(o) == Action::None && c.phase() == Phase::Off);
    o.hook = HookState::Owned; assert(c.arm(o));
    o.nowMs = 999; assert(c.tick(o) == Action::None && c.phase() == Phase::Off);
    o.nowMs = 1000; assert(c.arm(o)); c.onBite(o, 42, c.epoch(), o.nowMs);
    o.nowMs = 1150; assert(c.tick(o) == Action::Reel);
    c.inputFailed(); assert(c.phase() == Phase::Off);
    o.nowMs = 1000; assert(c.arm(o)); c.onBite(o, 42, c.epoch(), o.nowMs);
    o.nowMs = 1150; assert(c.tick(o) == Action::Reel);
    o.nowMs = 1200; o.hook = HookState::Absent; assert(c.tick(o) == Action::None);
    o.nowMs = 1700; assert(c.tick(o) == Action::Cast);
    o.nowMs = 1800; o.hook = HookState::Owned; o.hookId = 42;
    assert(c.tick(o) == Action::None && c.phase() == Phase::Off);

    // Unknown hook state, menus and a failed cast must stop instead of retrying.
    o = {1000, true, true, true, true, HookState::Owned, 7};
    assert(c.arm(o)); c.onBite(o, 7, c.epoch(), o.nowMs);
    o.nowMs = 1150; assert(c.tick(o) == Action::Reel);
    o.hook = HookState::Unknown; assert(c.tick(o) == Action::None && c.phase() == Phase::Off);
    o.hook = HookState::Owned; assert(c.arm(o));
    o.inGameplay = false; assert(c.tick(o) == Action::None && c.phase() == Phase::Off);
    o.inGameplay = true; assert(c.arm(o)); c.onBite(o, 7, c.epoch(), o.nowMs);
    o.nowMs += Controller::reelDelayMs; assert(c.tick(o) == Action::Reel);
    o.hook = HookState::Absent; assert(c.tick(o) == Action::None);
    o.nowMs += Controller::recastDelayMs; assert(c.tick(o) == Action::Cast);
    o.nowMs += Controller::confirmationTimeoutMs;
    assert(c.tick(o) == Action::None && c.phase() == Phase::Off);
    // A paused or stalled game must not replay a stale action when it resumes.
    o = {1000, true, true, true, true, HookState::Owned, 9};
    assert(c.arm(o)); c.onBite(o, 9, c.epoch(), o.nowMs);
    o.nowMs += Controller::biteExpiryMs;
    assert(c.tick(o) == Action::None && c.phase() == Phase::Off);
    o.nowMs = 1000; assert(c.arm(o)); c.onBite(o, 9, c.epoch(), o.nowMs);
    o.nowMs += Controller::reelDelayMs; assert(c.tick(o) == Action::Reel);
    o.hook = HookState::Absent; assert(c.tick(o) == Action::None);
    o.nowMs += Controller::recastExpiryMs;
    assert(c.tick(o) == Action::None && c.phase() == Phase::Off);
    // Queued events cannot gain a fresh bite window at consumption time.
    o = {1000, true, true, true, true, HookState::Owned, 12};
    assert(c.arm(o));
    o.nowMs = 2000;
    c.onBite(o, 12, c.epoch(), 1000); // too old
    c.onBite(o, 12, c.epoch(), 999);  // before arming
    c.onBite(o, 12, c.epoch(), 2001); // future timestamp
    assert(c.phase() == Phase::Waiting);
    c.onBite(o, 12, c.epoch(), 1800);
    assert(c.phase() == Phase::ReelDelay);
    assert(c.tick(o) == Action::Reel); // delay already elapsed at observation time
    std::cout << "Auto fishing logic tests passed\n";
}
