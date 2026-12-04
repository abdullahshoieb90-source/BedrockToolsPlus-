#pragma once

// Pure decision logic for the Hold Attack module.
//
// The module gives the player an on-screen button next to the vanilla attack
// button. The vanilla attack button swings once per tap; this one keeps
// swinging for as long as it is held down, which is what a player on a touch
// device needs for long fights that would otherwise be a stream of taps.
//
// Everything in this file is deliberately free of game pointers, clocks and
// launcher calls, so the timing rules can be tested on a host:
//
//   * one tap still means exactly one swing - the first swing lands on the
//     press, not after a delay, and no second swing follows if the finger
//     lifts inside the repeat interval;
//   * a held button repeats at a steady cadence, measured from the previous
//     accepted swing, so the first repeat is one interval after the press;
//   * nothing repeats while the module is off, while a screen is open, or
//     after a release/cancel - a stuck "held" state must never keep hitting.

#include <algorithm>
#include <chrono>
#include <cstdint>

namespace holdattack {

using Clock = std::chrono::steady_clock;
using TimePoint = Clock::time_point;

// Minecraft's own "no damage tick" cooldown is 10 ticks (0.5 s) in survival;
// a full-charge hit is 1.0 s on current builds. The default repeat interval
// sits between the two so a hold keeps swinging without being slowed to a
// crawl, and the player can raise it to one second for full-charge hits or
// drop it to 50 ms when they only care about knockback.
inline constexpr int minIntervalMs = 50;
inline constexpr int maxIntervalMs = 1000;
inline constexpr int defaultIntervalMs = 250;

// A press that is never followed by an Up event - a launcher that swallows the
// Up, an overlay torn down mid-press - would otherwise swing forever.
inline constexpr int defaultMaxHoldMs = 30 * 1000;

inline int clampInterval(int intervalMs) noexcept {
    return std::clamp(intervalMs, minIntervalMs, maxIntervalMs);
}

inline int clampMaxHold(int maxHoldMs) noexcept {
    return std::clamp(maxHoldMs, 1000, 120 * 1000);
}

// Everything the tick needs to know, captured once per call.
struct HoldState {
    bool holding = false;      // the button is physically down
    TimePoint pressedAt{};     // when the current hold started
    TimePoint lastSwingAt{};   // when a swing was last submitted
    std::uint64_t swings = 0;  // swings submitted during this hold
};

// What the caller should do for this tick.
struct TickResult {
    bool swing = false;
    bool releaseHold = false;  // the hold outlived its safety window
};

struct TickConfig {
    int intervalMs = defaultIntervalMs;
    int maxHoldMs = defaultMaxHoldMs;
};

// Starts a hold on the press. A press arriving while already holding is a
// duplicate event for the same finger and changes nothing.
inline TickResult beginHold(HoldState& state, TimePoint now) {
    TickResult result{};
    if (state.holding) return result;

    state.holding = true;
    state.pressedAt = now;
    state.lastSwingAt = now;
    // The swing itself belongs to the game tick that follows the press, where
    // a live player and a hit result exist; tickHold() emits it.
    state.swings = 0;
    result.swing = false;
    return result;
}

// Ends a hold. Safe to call for a press that never started.
inline void endHold(HoldState& state) noexcept {
    state.holding = false;
    state.pressedAt = {};
    state.swings = 0;
}

// Advances a held press. Returns whether to swing now, or to drop a hold whose
// release never arrived.
inline TickResult tickHold(HoldState& state, TickConfig config, TimePoint now) {
    TickResult result{};
    if (!state.holding) return result;

    if (now - state.pressedAt > std::chrono::milliseconds(clampMaxHold(config.maxHoldMs))) {
        endHold(state);
        result.releaseHold = true;
        return result;
    }

    // The first tick of a hold swings immediately; after that the cadence
    // applies. A hold that starts with no tick (the module was switched on
    // while the finger was already down) still swings once.
    const auto interval = std::chrono::milliseconds(clampInterval(config.intervalMs));
    if (state.swings == 0 || now - state.lastSwingAt >= interval) {
        state.lastSwingAt = now;
        ++state.swings;
        result.swing = true;
    }
    return result;
}

} // namespace holdattack
