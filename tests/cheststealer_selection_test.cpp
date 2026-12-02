#include "modules/misc/cheststealer_selection.hpp"
#include <array>
#include <cassert>
#include <iostream>
#include <random>
#include <vector>

using namespace cheststealer;
using State = Slot::State;
static Slot empty() { return {State::Empty, 0, 0, 0}; }
static Slot stack(std::uint64_t key, int n, int max = 64) {
    return {State::Occupied, key, n, max, Slot::Takeability::Allowed};
}

int main() {
    std::vector<Slot> chest(27, empty()), inventory(36, stack(2, 64));
    assert(selectCompleteStack(chest, inventory).status == SelectionStatus::ChestEmpty);
    chest[0] = stack(1, 60);
    assert(selectCompleteStack(chest, inventory).status == SelectionStatus::NoCompleteStackFits);
    inventory[0] = stack(1, 5);
    assert(selectCompleteStack(chest, inventory).status == SelectionStatus::NoCompleteStackFits);
    inventory[1] = stack(1, 63);
    assert(selectCompleteStack(chest, inventory).sourceSlot == 0);
    inventory[0] = stack(2, 64); inventory[1] = empty();
    assert(selectCompleteStack(chest, inventory).sourceSlot == 0);
    inventory[1] = stack(1, 63); chest[1] = stack(1, 1);
    assert(selectCompleteStack(chest, inventory).sourceSlot == 1); // skip larger stack
    chest[1].takeability = Slot::Takeability::Blocked;
    assert(selectCompleteStack(chest, inventory).status == SelectionStatus::NoCompleteStackFits);
    chest[1].takeability = Slot::Takeability::Unknown;
    assert(selectCompleteStack(chest, inventory).status == SelectionStatus::Invalid);
    chest[1].takeability = Slot::Takeability::Allowed;
    inventory[2] = {}; // unknown data, even beyond the first viable destination
    assert(selectCompleteStack(chest, inventory).status == SelectionStatus::Invalid);
    inventory[2] = empty(); inventory[1].maxCount = 16;
    assert(selectCompleteStack(chest, inventory).status == SelectionStatus::Invalid);
    chest.assign(27, empty()); inventory.assign(36, stack(2, 64));
    chest[0] = stack(3, 1, 1); // unstackable item
    inventory[1] = stack(3, 1, 1);
    assert(selectCompleteStack(chest, inventory).status == SelectionStatus::NoCompleteStackFits);
    inventory[2] = empty();
    assert(selectCompleteStack(chest, inventory).sourceSlot == 0);
    chest[0] = stack(1, 1);
    inventory[1] = stack(1, 0);
    assert(selectCompleteStack(chest, inventory).status == SelectionStatus::Invalid);
    inventory[1] = stack(0, 1);
    assert(selectCompleteStack(chest, inventory).status == SelectionStatus::Invalid);
    chest[0] = stack(1, 65);
    assert(selectCompleteStack(chest, inventory).status == SelectionStatus::Invalid);
    assert(selectCompleteStack({}, inventory).status == SelectionStatus::Invalid);
    std::vector<Slot> tooMany(55, empty());
    assert(selectCompleteStack(tooMany, inventory).status == SelectionStatus::Invalid);
    std::vector<Slot> tooManyDest(37, empty());
    assert(selectCompleteStack(chest, tooManyDest).status == SelectionStatus::Invalid);

    // Compare against independent total-capacity calculation across layouts.
    std::mt19937 rng(2026);
    for (int run = 0; run < 5000; ++run) {
        for (auto& s : chest) {
            unsigned v = rng() % 5;
            s = v ? stack(v, 1 + rng() % 64) : empty();
        }
        for (auto& s : inventory) {
            unsigned v = rng() % 5;
            s = v ? stack(v, 1 + rng() % 64) : empty();
        }
        int expected = -1;
        bool occupied = false;
        for (std::size_t i = 0; i < chest.size(); ++i) {
            auto src = chest[i];
            if (src.state != State::Occupied) continue;
            occupied = true;
            int available = 0;
            for (auto dst : inventory) {
                if (dst.state == State::Empty) available += 64;
                else if (dst.mergeKey == src.mergeKey) available += 64 - dst.count;
            }
            if (available >= src.count) { expected = static_cast<int>(i); break; }
        }
        auto result = selectCompleteStack(chest, inventory);
        assert(result.sourceSlot == expected);
        assert(result.status == (expected >= 0 ? SelectionStatus::Found :
                                 occupied ? SelectionStatus::NoCompleteStackFits : SelectionStatus::ChestEmpty));
    }
    std::cout << "ChestStealer selection tests passed\n";
}
