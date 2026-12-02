#pragma once

#include "cheststealer_controller.hpp"

namespace cheststealer {

// Optional, conservative host-side verification of a full move. This is not
// evidence that the frames are authoritative. The caller must independently
// prove that both frames are consistent server-confirmed states, represent the
// same live container/player and exact native destination set, and that no
// other operation could have produced the observed changes. The frames must use
// one stable collision-free identity mapping across BOTH snapshots: equality
// means exact item identity including every relevant component, not just that
// two stacks happen to be merge-compatible. Slot data must be complete. The
// caller must also establish that no hidden destinations or side effects exist.
// If any of these premises cannot be proved, do not call this as confirmation.
//
// Rejects unrelated changes and rearrangements even when they might be legal.
// Takeability is not compared: it describes permission, not item identity.
inline bool verifyExactTransfer(const Request& request, const Frame& before,
                                const Frame& after) noexcept {
    if (!request || !request.session || before.safety.session != request.session ||
        after.safety.session != request.session || before.chestSlots == 0 ||
        before.chestSlots > before.chest.size() || before.inventorySlots == 0 ||
        before.inventorySlots > before.inventory.size() ||
        before.chestSlots != after.chestSlots || before.inventorySlots != after.inventorySlots ||
        before.safety.chestSize < 0 || after.safety.chestSize < 0 ||
        static_cast<std::size_t>(before.safety.chestSize) != before.chestSlots ||
        static_cast<std::size_t>(after.safety.chestSize) != after.chestSlots ||
        request.sourceSlot < 0 || static_cast<std::size_t>(request.sourceSlot) >= before.chestSlots)
        return false;

    auto valid = [](const Slot& s) noexcept {
        if (s.state == Slot::State::Empty)
            return s.mergeKey == 0 && s.count == 0 && s.maxCount == 0;
        return s.state == Slot::State::Occupied && s.mergeKey != 0 &&
               s.maxCount > 0 && s.maxCount <= 64 && s.count > 0 && s.count <= s.maxCount;
    };
    auto sameItem = [](const Slot& a, const Slot& b) noexcept {
        return a.state == b.state && a.mergeKey == b.mergeKey &&
               a.count == b.count && a.maxCount == b.maxCount;
    };
    const auto& source = before.chest[static_cast<std::size_t>(request.sourceSlot)];
    if (!valid(source) || source.state != Slot::State::Occupied ||
        source.takeability != Slot::Takeability::Allowed) return false;

    for (std::size_t i = 0; i < before.chestSlots; ++i) {
        const auto& a = before.chest[i];
        const auto& b = after.chest[i];
        if (!valid(a) || !valid(b)) return false;
        if ((a.state == Slot::State::Occupied && a.mergeKey == source.mergeKey && a.maxCount != source.maxCount) ||
            (b.state == Slot::State::Occupied && b.mergeKey == source.mergeKey && b.maxCount != source.maxCount)) return false;
        if (i == static_cast<std::size_t>(request.sourceSlot)) {
            if (b.state != Slot::State::Empty) return false;
        } else if (!sameItem(a, b)) return false;
    }

    int gained = 0;
    for (std::size_t i = 0; i < before.inventorySlots; ++i) {
        const auto& a = before.inventory[i];
        const auto& b = after.inventory[i];
        if (!valid(a) || !valid(b)) return false;
        if ((a.state == Slot::State::Occupied && a.mergeKey == source.mergeKey && a.maxCount != source.maxCount) ||
            (b.state == Slot::State::Occupied && b.mergeKey == source.mergeKey && b.maxCount != source.maxCount)) return false;
        if (sameItem(a, b)) continue;
        if (b.state != Slot::State::Occupied || b.mergeKey != source.mergeKey ||
            b.maxCount != source.maxCount) return false;
        if (a.state == Slot::State::Empty) gained += b.count;
        else if (a.mergeKey == source.mergeKey && a.maxCount == source.maxCount &&
                 b.count > a.count) gained += b.count - a.count;
        else return false;
    }
    return gained == source.count;
}

} // namespace cheststealer
