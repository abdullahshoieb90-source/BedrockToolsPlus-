#include "modules/misc/cheststealer_policy.hpp"
#include <cassert>
#include <iostream>

using namespace cheststealer;

int main() {
    Policy p;
    Snapshot s{1000, 7, true, true, true, true, true, true, true, true, 4, 27, false};
    auto bad = s;
    bad.serverSyncVerified = false; assert(!p.open(bad));
    bad = s; bad.chestVerified = false; assert(!p.open(bad));
    bad = s; bad.cursorEmpty = false; assert(!p.open(bad));
    bad = s; bad.chestSize = 55; assert(!p.open(bad));
    assert(p.open(s));
    assert(!p.tick(s));
    s.nowMs = 1150;
    auto first = p.tick(s);
    assert(first && first.sourceSlot == 4 && first.session == 7);
    assert(p.phase() == Phase::AwaitConfirmation && !p.tick(s));
    p.confirm(s, first.sequence + 1, Confirmation::Accepted);
    assert(p.phase() == Phase::AwaitConfirmation);
    p.confirm(s, first.sequence, Confirmation::None);
    assert(p.phase() == Phase::AwaitConfirmation);
    p.confirm(s, first.sequence, Confirmation::Accepted);
    assert(p.phase() == Phase::Ready && !p.tick(s));
    s.nowMs = 1300; s.sourceSlot = 5;
    auto second = p.tick(s); assert(second && second.sequence != first.sequence);
    p.confirm(s, first.sequence, Confirmation::Accepted);
    assert(p.phase() == Phase::AwaitConfirmation);
    p.confirm(s, second.sequence, Confirmation::Unknown);
    assert(p.phase() == Phase::Stopped && !p.tick(s));

    assert(p.open(s)); s.nowMs += Policy::delayMs;
    auto third = p.tick(s); assert(third);
    s.nowMs += Policy::confirmationTimeoutMs;
    p.confirm(s, third.sequence, Confirmation::Accepted);
    assert(p.phase() == Phase::Stopped);
    assert(p.open(s)); s.nowMs += Policy::delayMs;
    assert(p.tick(s)); s.nowMs += Policy::confirmationTimeoutMs;
    assert(!p.tick(s) && p.phase() == Phase::Stopped);

    assert(p.open(s)); s.session++;
    assert(!p.tick(s) && p.phase() == Phase::Stopped);
    assert(p.open(s)); s.nowMs--;
    assert(!p.tick(s) && p.phase() == Phase::Stopped);
    s.nowMs++; assert(p.open(s)); s.inventoryHasCapacity = false;
    assert(!p.tick(s) && p.phase() == Phase::Stopped);
    s.inventoryHasCapacity = true; s.sourceSlot = 27;
    assert(p.open(s)); assert(!p.tick(s) && p.phase() == Phase::Stopped);
    s.sourceSlot = 0; assert(p.open(s)); s.chestEmpty = true;
    assert(!p.tick(s) && p.phase() == Phase::Finished);
    assert(!p.tick(s));
    s.chestEmpty = false; assert(p.open(s)); s.nowMs += Policy::delayMs;
    assert(p.tick(s)); p.requestFailed(); assert(p.phase() == Phase::Stopped);
    assert(p.open(s)); s.inputIdle = false;
    assert(!p.tick(s) && p.phase() == Phase::Stopped);
    std::cout << "ChestStealer policy tests passed\n";
}
