#pragma once

// Click Limiter rate-limiting logic.
//
// Platform-independent on purpose: no game hooks, no input injection, no
// network operations and no clock reads live in this file. Everything here is
// driven by an explicit `nowMs` and an explicit random sample, so the whole
// limiter can be asserted tick by tick in tests/clicklimiter_logic_test.cpp.
//
// The limiter is an interval limiter, not a "N clicks inside a rolling second"
// counter, and that choice is the point of the module:
//
//   * A window counter lets all N clicks land at once and then goes quiet.
//     That burst-then-silence shape is exactly what an auto-clicker produces
//     and exactly what a server-side CPS check looks for.
//   * An interval limiter enforces a minimum gap between two consecutive
//     actions, so the resulting cadence is spread out and the configured CPS
//     is a hard ceiling that no burst can exceed.
//
// Jitter is applied asymmetrically: it can only ever LENGTHEN a gap, never
// shorten one (see intervalMs()). A symmetric jitter would let roughly half
// the gaps fall below the base interval and push the achieved rate above the
// configured cap, which would quietly break the ceiling the setting promises.
// The cost is that the mean rate sits a little under the cap, which is the
// right trade for a limiter whose job is to stay under a threshold.

#include <array>
#include <cstddef>
#include <cstdint>

namespace clicklimiter {

// One budget per thing a click can do. Placing a block, eating, drawing a bow
// and touching an entity all share the Use budget, because on the client they
// are the same physical click (a use-on that may nest a build).
enum class Action : std::uint8_t {
    Attack,
    Use,
    Break,
    // The per-tick repeat the game drives while a destroy target is held down.
    // Its own budget because it is not a click at all: capping it changes how
    // fast a block breaks, so it defaults to the vanilla tick rate and is
    // transparent until the player lowers it.
    HoldBreak
};

inline constexpr std::size_t kActionCount = 4;

// Menu slider bounds. The launcher gives every key containing "cps" a 1..30
// slider (see src/launcher/ModuleMenu.cpp); these constants keep the logic's
// own clamping identical to what the UI can produce.
inline constexpr int kMinCps = 1;
inline constexpr int kMaxCps = 30;
inline constexpr int kMaxJitterPercent = 100;

// Minecraft Bedrock ticks at 20 Hz, and hold-to-mine calls the destroy repeat
// at most once per tick, so 20 CPS is "do not change anything".
inline constexpr int kVanillaHoldBreakCps = 20;

// Slack granted to the hold-to-mine repeat only, in milliseconds. See
// slackMs() for why it exists and why nothing else gets one.
inline constexpr std::uint64_t kHoldBreakSlackMs = 6;

struct Settings {
    bool attackLimit = true;
    int attackCps = 12;
    bool useLimit = true;
    int useCps = 15;
    bool breakLimit = true;
    int breakCps = 15;
    int holdBreakCps = kVanillaHoldBreakCps;
    // 0 = metronomic gaps, 100 = gaps up to twice the base interval.
    int jitterPercent = 25;

    bool operator==(const Settings&) const = default;
};

inline std::size_t index(Action action) noexcept {
    return static_cast<std::size_t>(action);
}

// Clamps one CPS value into the range the menu slider can produce.
inline int clampCps(int cps) noexcept {
    if (cps < kMinCps) return kMinCps;
    if (cps > kMaxCps) return kMaxCps;
    return cps;
}

// Returns a copy with every field inside its representable range. A hand-edited
// config.json can hold anything, and the limiter's interval maths divides by
// the CPS value, so normalising once at the boundary keeps the hot path free of
// defensive branches.
//
// The CPS values are deliberately clamped rather than zeroed when their
// category toggle is off: cpsFor() applies the toggle, so a value survives a
// round trip through the config and switching a category back on restores the
// rate the player had chosen instead of silently resetting it to the minimum.
inline Settings normalized(Settings settings) noexcept {
    settings.attackCps = clampCps(settings.attackCps);
    settings.useCps = clampCps(settings.useCps);
    settings.breakCps = clampCps(settings.breakCps);
    settings.holdBreakCps = clampCps(settings.holdBreakCps);
    if (settings.jitterPercent < 0) settings.jitterPercent = 0;
    if (settings.jitterPercent > kMaxJitterPercent) settings.jitterPercent = kMaxJitterPercent;
    return settings;
}

// The budget for one action. 0 means "not limited", which is what a disabled
// category reports - it never means "no clicks allowed".
inline int cpsFor(Action action, const Settings& settings) noexcept {
    switch (action) {
        case Action::Attack: return settings.attackLimit ? settings.attackCps : 0;
        case Action::Use: return settings.useLimit ? settings.useCps : 0;
        case Action::Break: return settings.breakLimit ? settings.breakCps : 0;
        // Hold mining has no toggle of its own: it is a kind of breaking, so it
        // follows Break Limit.
        case Action::HoldBreak: return settings.breakLimit ? settings.holdBreakCps : 0;
    }
    return 0;
}

// Maps a 32-bit random sample onto 0..1000, i.e. a per-mille of the base gap.
// Takes the sample as an argument instead of owning a generator so a test can
// pin the exact gap it expects.
inline int jitterPermille(std::uint32_t sample) noexcept {
    return static_cast<int>(sample % 1001u);
}

// The gap that must elapse after an admitted action before the next one of the
// same kind may pass, in milliseconds. Works in tenths of a millisecond and
// rounds half up, so a 30 CPS cap yields a 33 ms gap rather than truncating to
// 33.333 -> 33 and silently allowing 30.3 CPS.
inline std::uint64_t intervalMs(int cps, int jitterPercent, std::uint32_t sample) noexcept {
    if (cps <= 0) return 0; // unlimited
    const auto rate = static_cast<std::uint64_t>(cps);
    const std::uint64_t baseTenths = 10000ull / rate;

    std::uint64_t jitter = 0;
    if (jitterPercent > 0) {
        const auto percent = static_cast<std::uint64_t>(
            jitterPercent > kMaxJitterPercent ? kMaxJitterPercent : jitterPercent);
        const auto permille = static_cast<std::uint64_t>(jitterPermille(sample));
        jitter = baseTenths * percent * permille / 100000ull;
    }

    const std::uint64_t totalTenths = baseTenths + jitter;
    return (totalTenths + 5ull) / 10ull;
}

// A tiny deterministic generator. The game thread asks it for one sample per
// click; nothing else needs randomness, and keeping the state in the module
// (not in a global) means a test can construct its own.
class Xorshift32 {public:
    explicit Xorshift32(std::uint32_t seed = 0x9E3779B9u) noexcept
        : mState(seed != 0 ? seed : 0x9E3779B9u) {}

    std::uint32_t next() noexcept {
        std::uint32_t value = mState;
        value ^= value << 13;
        value ^= value >> 17;
        value ^= value << 5;
        mState = value;
        return value;
    }

private:
    std::uint32_t mState;
};

// Per-action policy, kept in one place so the ceiling each setting promises is
// explicit and can be asserted on its own.
//
//   * Attack / Use / Break are real clicks. They get the full jitter and no
//     slack, so the configured CPS is a hard ceiling and the resulting cadence
//     is not metronomic.
//   * HoldBreak is driven by the game's own 20 Hz tick, not by the player, so
//     neither device helps and both hurt: jitter would make the threshold
//     randomly stricter than the tick it is meant to let through, and a
//     millisecond-granular gap of exactly 50 ms would drop ticks on ordinary
//     sub-millisecond timing noise. It therefore gets no jitter and a small
//     slack instead, which keeps the default (20 CPS) transparent while any
//     lower value still measurably slows mining.
inline int jitterFor(Action action, const Settings& settings) noexcept {
    return action == Action::HoldBreak ? 0 : settings.jitterPercent;
}

inline std::uint64_t slackMs(Action action) noexcept {
    return action == Action::HoldBreak ? kHoldBreakSlackMs : 0;
}

class Limiter {
public:
    // Decides one click. Returns true when the action may run and false when
    // the caller must drop it.
    //
    // `nowMs` must be monotonic. A backwards jump (which steady_clock cannot
    // produce) would only ever make the limiter stricter, never looser: `next`
    // is compared with `<`, so an earlier timestamp is simply still too soon.
    bool admit(Action action, std::uint64_t nowMs, const Settings& settings,
               std::uint32_t sample) noexcept {
        const std::size_t slot = index(action);
        const int cps = cpsFor(action, settings);
        if (cps <= 0) return true; // category disabled

        const std::uint64_t gap = intervalMs(cps, jitterFor(action, settings), sample);
        if (nowMs + slackMs(action) < mNextAllowedMs[slot]) {
            ++mDropped[slot];
            return false;
        }

        mNextAllowedMs[slot] = nowMs + gap;
        ++mAdmitted[slot];
        return true;
    }

    // Forgets every pending gap and the counters. Called when the module is
    // switched on or off so a re-enabled limiter never inherits a gap that was
    // scheduled before it was disabled.
    void reset() noexcept {
        mNextAllowedMs.fill(0);
        mAdmitted.fill(0);
        mDropped.fill(0);
    }

    std::uint64_t nextAllowedMs(Action action) const noexcept {
        return mNextAllowedMs[index(action)];
    }

    std::uint64_t admitted(Action action) const noexcept { return mAdmitted[index(action)]; }
    std::uint64_t dropped(Action action) const noexcept { return mDropped[index(action)]; }

private:
    std::array<std::uint64_t, kActionCount> mNextAllowedMs{};
    std::array<std::uint64_t, kActionCount> mAdmitted{};
    std::array<std::uint64_t, kActionCount> mDropped{};
};

// ---------------------------------------------------------------------------
// Lock-free settings hand-off.
//
// The menu thread writes settings; the game thread reads them on every click.
// Packing the whole snapshot into one word makes that hand-off a single atomic
// load, so the click path takes no lock and can never observe a half-applied
// change (for example a new CPS paired with an old category toggle).
//
// Layout, low bits first:
//     bits  0.. 6   jitterPercent   (0..100,  7 bits)
//     bit   7       attackLimit
//     bit   8       useLimit
//     bit   9       breakLimit
//     bits 10..14   attackCps       (1..30,   5 bits)
//     bits 15..19   useCps
//     bits 20..24   breakCps
//     bits 25..29   holdBreakCps
//
// pack() normalises first, so unpack(pack(s)) == normalized(s) always holds and
// an unpacked snapshot never needs clamping again.
// ---------------------------------------------------------------------------

inline constexpr std::uint32_t kCpsMask = 0x1Fu;      // 5 bits, 0..31
inline constexpr std::uint32_t kJitterMask = 0x7Fu;   // 7 bits, 0..127

inline std::uint32_t pack(const Settings& input) noexcept {
    const Settings s = normalized(input);
    return (static_cast<std::uint32_t>(s.jitterPercent) & kJitterMask) |
           (s.attackLimit ? (1u << 7) : 0u) |
           (s.useLimit ? (1u << 8) : 0u) |
           (s.breakLimit ? (1u << 9) : 0u) |
           ((static_cast<std::uint32_t>(s.attackCps) & kCpsMask) << 10) |
           ((static_cast<std::uint32_t>(s.useCps) & kCpsMask) << 15) |
           ((static_cast<std::uint32_t>(s.breakCps) & kCpsMask) << 20) |
           ((static_cast<std::uint32_t>(s.holdBreakCps) & kCpsMask) << 25);
}

inline Settings unpack(std::uint32_t packed) noexcept {
    Settings s;
    s.jitterPercent = static_cast<int>(packed & kJitterMask);
    s.attackLimit = (packed & (1u << 7)) != 0;
    s.useLimit = (packed & (1u << 8)) != 0;
    s.breakLimit = (packed & (1u << 9)) != 0;
    s.attackCps = static_cast<int>((packed >> 10) & kCpsMask);
    s.useCps = static_cast<int>((packed >> 15) & kCpsMask);
    s.breakCps = static_cast<int>((packed >> 20) & kCpsMask);
    s.holdBreakCps = static_cast<int>((packed >> 25) & kCpsMask);
    return s;
}

} // namespace clicklimiter
