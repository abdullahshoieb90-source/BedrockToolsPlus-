#include "modules/misc/autofishing_session.hpp"

#include <cassert>
#include <iostream>

using namespace autofishing;

int main() {
    Session s;
    SessionKey key{1, 2, 3};
    Observation o{1000, true, true, true, true, HookState::Owned, 42};
    assert(!s.arm({}, o));
    assert(s.arm(key, o));
    auto oldEpoch = s.epoch();
    BiteEvent bite{key, 42, oldEpoch, 1000};
    auto otherWorld = key; otherWorld.world = 4;
    auto otherRod = key; otherRod.rod = 5;

    // A late event from a different session is ignored, without stopping the
    // present session or causing any actions.
    auto late = bite; late.session = otherWorld;
    s.onBite(key, o, late);
    assert(s.phase() == Phase::Waiting);
    assert(s.tick(key, o) == Action::None);

    s.onBite(key, o, bite);
    o.nowMs = 1150;
    assert(s.tick(key, o) == Action::Reel);
    assert(s.tick(key, o) == Action::None);
    o.nowMs = 1200; o.hook = HookState::Absent; o.hookId = 0;
    assert(s.tick(key, o) == Action::None);
    o.nowMs = 1700;
    assert(s.tick(key, o) == Action::Cast);
    o.nowMs = 1800; o.hook = HookState::Owned; o.hookId = 43;
    assert(s.tick(key, o) == Action::None);
    assert(s.phase() == Phase::Waiting && s.epoch() != oldEpoch);
    // A delayed event cannot affect a later arm even if the hook ID is reused.
    const auto previousEpoch = s.epoch();
    assert(s.arm(key, o));
    late = {key, 43, previousEpoch, 1800};
    s.onBite(key, o, late);
    assert(s.phase() == Phase::Waiting);

    // Changing the selected rod, world, or player fails closed and never
    // resumes automatically when the original identity reappears.
    s.onBite(key, o, {key, 43, s.epoch(), 1800});
    o.nowMs = 1950;
    assert(s.tick(otherRod, o) == Action::None && s.phase() == Phase::Off);
    assert(s.tick(key, o) == Action::None && s.phase() == Phase::Off);
    assert(s.arm(key, o));
    assert(s.tick(otherWorld, o) == Action::None && s.phase() == Phase::Off);
    assert(s.arm(key, o));
    auto otherPlayer = key; otherPlayer.player = 8;
    s.onBite(otherPlayer, o, {key, 43, s.epoch(), o.nowMs});
    assert(s.phase() == Phase::Off);

    // A rejected input remains stopped; only a new explicit arm can resume.
    assert(s.arm(key, o));
    s.onBite(key, o, {key, 43, s.epoch(), o.nowMs});
    o.nowMs += Controller::reelDelayMs;
    assert(s.tick(key, o) == Action::Reel);
    s.inputFailed();
    assert(s.tick(key, o) == Action::None && s.phase() == Phase::Off);
    assert(s.arm(key, o));
    o.rodVerified = false;
    assert(s.tick(key, o) == Action::None && s.phase() == Phase::Off);

    std::cout << "Auto fishing session tests passed\n";
}
