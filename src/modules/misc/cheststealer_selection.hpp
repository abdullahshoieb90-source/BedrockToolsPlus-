#pragma once

// Host-only selection logic. This does not read the game or perform a transfer.
#include <cstddef>
#include <cstdint>
#include <span>

namespace cheststealer {

// The adapter must derive mergeKey from the game's exact stack compatibility
// rules (including metadata, enchantments, damage and components). It must not
// use an item name or numeric item ID alone. Equal keys must mean mergeable in
// BOTH directions; keys are meaningful only for this consistent snapshot.
struct Slot {
    enum class State { Unknown, Empty, Occupied };
    State state = State::Unknown;
    std::uint64_t mergeKey = 0;
    int count = 0;
    int maxCount = 0;
    // For chest slots only, the adapter must positively determine whether the
    // player may take this stack, including item-lock and server restrictions.
    enum class Takeability { Unknown, Allowed, Blocked };
    Takeability takeability = Takeability::Unknown;
};

// NoCompleteStackFits also covers occupied slots that are all blocked; it
// must not be presented as proof that the player's inventory is literally full.
enum class SelectionStatus { Invalid, ChestEmpty, NoCompleteStackFits, Found };
struct Selection {
    SelectionStatus status = SelectionStatus::Invalid;
    int sourceSlot = -1;
};

// Input must be one consistent, authoritative snapshot of the exact chest and
// main inventory slots used by the native auto-place destination order. Only
// include destinations proved to accept every chest stack and only if the
// native operation is proved to stay within them. Unknown slots fail closed.
// Deliberately avoids partial transfers; another snapshot is required after an
// acknowledgement. A caller must revalidate before invoking a native action.
inline Selection selectCompleteStack(std::span<const Slot> chest,
                                     std::span<const Slot> inventory) noexcept {
    if (chest.empty() || chest.size() > 54 || inventory.empty() || inventory.size() > 36)
        return {};
    auto valid = [](const Slot& s) noexcept {
        if (s.state == Slot::State::Empty)
            return s.mergeKey == 0 && s.count == 0 && s.maxCount == 0;
        if (s.state != Slot::State::Occupied) return false;
        // 64 is a conservative cap; do not infer that unknown items can stack.
        return s.mergeKey != 0 && s.maxCount > 0 && s.maxCount <= 64 &&
               s.count > 0 && s.count <= s.maxCount;
    };
    for (const auto& s : chest) {
        if (!valid(s)) return {};
        if (s.state == Slot::State::Occupied && s.takeability == Slot::Takeability::Unknown) return {};
        if (s.state == Slot::State::Occupied && s.takeability != Slot::Takeability::Allowed &&
            s.takeability != Slot::Takeability::Blocked) return {};
    }
    for (const auto& s : inventory) if (!valid(s)) return {};
    // Conflicting limits for supposedly identical stacks signal bad evidence.
    for (const auto& src : chest) {
        if (src.state != Slot::State::Occupied) continue;
        for (const auto& dst : inventory)
            if (dst.state == Slot::State::Occupied && dst.mergeKey == src.mergeKey &&
                dst.maxCount != src.maxCount) return {};
        for (const auto& other : chest)
            if (other.state == Slot::State::Occupied && other.mergeKey == src.mergeKey &&
                other.maxCount != src.maxCount) return {};
    }
    bool any = false;
    for (std::size_t i = 0; i < chest.size(); ++i) {
        const auto& src = chest[i];
        if (src.state != Slot::State::Occupied) continue;
        any = true;
        if (src.takeability == Slot::Takeability::Blocked) continue;
        int remaining = src.count;
        for (const auto& dst : inventory) {
            if (dst.state == Slot::State::Empty) remaining -= src.maxCount;
            else if (dst.mergeKey == src.mergeKey) remaining -= dst.maxCount - dst.count;
            if (remaining <= 0) return {SelectionStatus::Found, static_cast<int>(i)};
        }
    }
    return {any ? SelectionStatus::NoCompleteStackFits : SelectionStatus::ChestEmpty, -1};
}

} // namespace cheststealer
