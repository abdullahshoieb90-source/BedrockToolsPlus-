#include "modules/misc/cheststealer_verification.hpp"
#include <algorithm>
#include <cassert>
#include <iostream>
#include <random>

using namespace cheststealer;

static Slot empty() { return {Slot::State::Empty, 0, 0, 0}; }
static Slot stack(std::uint64_t key, int count, int limit = 64) {
    return {Slot::State::Occupied, key, count, limit, Slot::Takeability::Allowed};
}

int main() {
    Frame before{};
    before.safety.session = 42;
    before.safety.chestSize = 27;
    before.chestSlots = 27;
    before.inventorySlots = 36;
    before.chest.fill(empty());
    before.inventory.fill(empty());
    before.chest[3] = stack(11, 20);
    before.chest[4] = stack(22, 9);
    before.inventory[0] = stack(11, 60);
    before.inventory[2] = stack(33, 5);
    Frame after = before;
    after.chest[3] = empty();
    after.inventory[0] = stack(11, 64);
    after.inventory[1] = stack(11, 16);
    Request req{3, 42, 1};
    assert(verifyExactTransfer(req, before, after));

    auto failAfter = [&](const Frame& candidate) { assert(!verifyExactTransfer(req, before, candidate)); };
    auto f = after; f.chest[3] = stack(11, 1); failAfter(f); // partial source
    f = after; f.inventory[1] = stack(11, 15); failAfter(f); // partial destination
    f = after; f.inventory[1] = stack(11, 17); failAfter(f); // extra items
    f = after; f.chest[4] = empty(); failAfter(f); // another source changed
    f = after; f.inventory[2] = empty(); failAfter(f); // unrelated inventory changed
    f = after; f.inventory[1] = stack(99, 16); failAfter(f); // wrong identity
    f = after; f.inventory[0] = stack(11, 59); failAfter(f); // rearrangement/loss
    f = after; f.inventory[1] = stack(11, 16, 32); failAfter(f); // mismatched limit
    f = after; f.inventory[1] = stack(11, 65); failAfter(f); // invalid count
    f = after; f.inventory[35] = {}; failAfter(f); // unknown destination
    f = after; f.safety.session++; failAfter(f);
    f = after; f.chestSlots = 28; failAfter(f);
    f = after; f.safety.chestSize = 54; failAfter(f);
    f = before; f.chest[3].takeability = Slot::Takeability::Unknown;
    assert(!verifyExactTransfer(req, f, after));
    f = before; f.inventory[10] = stack(11, 1, 32);
    auto conflicting = after; conflicting.inventory[10] = f.inventory[10];
    assert(!verifyExactTransfer(req, f, conflicting));
    assert(!verifyExactTransfer(Request{3, 42, 0}, before, after));
    assert(!verifyExactTransfer(Request{-1, 42, 1}, before, after));
    assert(!verifyExactTransfer(Request{27, 42, 1}, before, after));

    // Exercise exact conservation across partial and empty destination slots.
    std::mt19937 rng(1234);
    for (int n = 0; n < 5000; ++n) {
        int count = 1 + static_cast<int>(rng() % 64);
        int oldCount = 1 + static_cast<int>(rng() % 63);
        int merged = std::min(count, 64 - oldCount);
        Frame a = before;
        a.chest[3] = stack(11, count);
        a.inventory[0] = stack(11, oldCount);
        Frame b = a;
        b.chest[3] = empty();
        b.inventory[0] = stack(11, oldCount + merged);
        if (count > merged) b.inventory[1] = stack(11, count - merged);
        assert(verifyExactTransfer(req, a, b));
        b.chest[4] = empty();
        assert(!verifyExactTransfer(req, a, b));
    }
    std::cout << "ChestStealer transfer verification tests passed\n";
}
