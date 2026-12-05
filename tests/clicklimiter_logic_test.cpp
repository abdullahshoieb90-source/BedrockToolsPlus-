// Unit tests for the Click Limiter rate-limiting logic.
//
// Pure header logic: no game, no preloader and no JSON, so this runs anywhere.
// Build and run standalone with:
//
//     g++ -std=c++20 -I include -I src tests/clicklimiter_logic_test.cpp
//         -o /tmp/clicklimiter_logic_test
//     /tmp/clicklimiter_logic_test
//
// What is pinned here, and why it matters:
//   * the configured CPS is a HARD ceiling - jitter can only lengthen a gap, so
//     no burst can push the achieved rate above it
//   * a 20 Hz hold-to-mine cadence passes untouched at the default settings.
//     This is the regression that the per-action slack and the "no jitter for
//     HoldBreak" rule exist for: a millisecond-granular 50 ms gap drops real
//     ticks on sub-millisecond timing noise, which would silently halve mining
//     speed for a player who never lowered the setting
//   * budgets are independent, so attacking at the cap never starves placing
//   * a CPS value survives its category toggle being switched off and back on

#include "modules/misc/clicklimiter_logic.hpp"

#include <cstdio>

using namespace clicklimiter;

namespace {

int g_failures = 0;

void check(bool condition, const char* what) {
    if (condition) std::printf("  ok   %s\n", what);
    else { std::printf("  FAIL %s\n", what); ++g_failures; }
}

// Admits `count` attempts spaced `stepMs` apart, starting at `startMs`, and
// returns how many passed.
int countAdmitted(Limiter& limiter, Action action, const Settings& settings, std::uint64_t startMs,
                  std::uint64_t stepMs, int count, std::uint32_t sample = 0) {
    int admitted = 0;
    for (int i = 0; i < count; ++i) {
        if (limiter.admit(action, startMs + stepMs * static_cast<std::uint64_t>(i), settings, sample))
            ++admitted;
    }
    return admitted;
}

} // namespace

int main() {
    std::printf("Click Limiter logic\n");

    // --- interval maths -----------------------------------------------------
    check(intervalMs(10, 0, 0) == 100, "10 CPS -> 100 ms gap");
    check(intervalMs(20, 0, 0) == 50, "20 CPS -> 50 ms gap (one game tick)");
    check(intervalMs(12, 0, 0) == 83, "12 CPS -> 83 ms gap");
    // 1000/30 is 33.33 ms; truncating to 33 would quietly allow 30.3 CPS.
    check(intervalMs(30, 0, 0) == 33, "30 CPS rounds half up, not down");
    check(intervalMs(15, 0, 0) == 67, "15 CPS -> 67 ms gap");
    check(intervalMs(1, 0, 0) == 1000, "1 CPS -> 1000 ms gap");
    check(intervalMs(0, 0, 0) == 0, "0 CPS means unlimited");
    check(intervalMs(-5, 0, 0) == 0, "a negative CPS means unlimited, not 'never'");

    // --- jitter is a ceiling-preserving spread ------------------------------
    check(jitterPermille(0) == 0, "jitter permille floor is 0");
    check(jitterPermille(1000) == 1000, "jitter permille ceiling is 1000");
    check(jitterPermille(2002) == 0, "jitter permille wraps");

    bool monotonic = true;
    bool bounded = true;
    const std::uint64_t base = intervalMs(12, 0, 0);
    for (std::uint32_t sample = 0; sample < 4096; ++sample) {
        const std::uint64_t withJitter = intervalMs(12, 25, sample);
        // Never shorter than the base gap: that is what keeps the CPS cap hard.
        if (withJitter < base) monotonic = false;
        // Never more than double it at 25% jitter.
        if (withJitter > base + base * 25 / 100 + 1) bounded = false;
    }
    check(monotonic, "jitter never shortens a gap below the base interval");
    check(bounded, "jitter stays inside the configured percentage");

    bool spreadSeen = false;
    for (std::uint32_t sample = 0; sample < 4096 && !spreadSeen; ++sample) {
        if (intervalMs(12, 25, sample) != base) spreadSeen = true;
    }
    check(spreadSeen, "jitter actually varies the gap (not metronomic)");
    check(intervalMs(12, 0, 12345) == base, "0% jitter ignores the sample");

    // At 100% jitter and the widest sample the gap is exactly twice the base.
    check(intervalMs(10, 100, 1000) == 200, "100% jitter at permille 1000 doubles the gap");

    // --- hard ceiling -------------------------------------------------------
    {
        Settings s;
        s.attackCps = 10;
        s.jitterPercent = 100;
        Limiter limiter;
        check(limiter.admit(Action::Attack, 0, s, 1000), "first click always passes");
        check(limiter.nextAllowedMs(Action::Attack) == 200, "the gap is scheduled from the admit time");
        check(!limiter.admit(Action::Attack, 100, s, 1000), "a click inside the gap is dropped");
        check(!limiter.admit(Action::Attack, 199, s, 1000), "still dropped one ms early");
        check(limiter.admit(Action::Attack, 200, s, 1000), "admitted exactly at the gap boundary");
        check(limiter.admitted(Action::Attack) == 2, "admitted counter counts only passes");
        check(limiter.dropped(Action::Attack) == 2, "dropped counter counts only refusals");
    }

    // A sustained 100 Hz hammer against a 10 CPS cap must never exceed the cap.
    {
        Settings s;
        s.attackCps = 10;
        s.jitterPercent = 0;
        Limiter limiter;
        const int admitted = countAdmitted(limiter, Action::Attack, s, 0, 10, 100);
        check(admitted == 10, "1000 ms of 100 Hz hammering yields exactly 10 clicks");
    }
    {
        Settings s;
        s.attackCps = 10;
        s.jitterPercent = 100;
        Limiter limiter;
        int admitted = 0;
        std::uint32_t sample = 1;
        for (std::uint64_t t = 0; t < 1000; t += 10) {
            if (limiter.admit(Action::Attack, t, s, sample)) ++admitted;
            sample = sample * 1103515245u + 12345u; // vary the gap every attempt
        }
        check(admitted <= 10, "jitter can only lower the achieved rate, never raise it");
        check(admitted >= 5, "jitter still lets a reasonable share through");
    }

    // --- budgets are independent --------------------------------------------
    {
        Settings s;
        s.attackCps = 20;
        s.useCps = 20;
        s.breakCps = 20;
        s.jitterPercent = 0;
        Limiter limiter;
        check(limiter.admit(Action::Attack, 0, s, 0), "attack admitted");
        check(limiter.admit(Action::Use, 0, s, 0), "use admitted in the same millisecond");
        check(limiter.admit(Action::Break, 0, s, 0), "break admitted in the same millisecond");
        check(limiter.admit(Action::HoldBreak, 0, s, 0), "hold break admitted too");
        check(!limiter.admit(Action::Attack, 1, s, 0), "a second attack is still dropped");
        check(limiter.admitted(Action::Attack) == 1 && limiter.admitted(Action::Use) == 1,
              "each budget counts separately");
    }

    // --- category toggles ----------------------------------------------------
    {
        Settings s;
        s.attackLimit = false;
        s.useLimit = false;
        s.breakLimit = false;
        Limiter limiter;
        int admitted = 0;
        for (int i = 0; i < 50; ++i) {
            if (limiter.admit(Action::Attack, 0, s, 0)) ++admitted;
            if (limiter.admit(Action::Use, 0, s, 0)) ++admitted;
            if (limiter.admit(Action::Break, 0, s, 0)) ++admitted;
            // Hold mining follows Break Limit.
            if (limiter.admit(Action::HoldBreak, 0, s, 0)) ++admitted;
        }
        check(admitted == 200, "disabled categories never drop a click");
        check(cpsFor(Action::Attack, s) == 0, "a disabled category reports 0 CPS");
    }

    // --- hold-to-mine is transparent at the default --------------------------
    // The game drives this at 20 Hz. At the shipped default (20 CPS) not one
    // tick may be dropped, including when the tick timestamps wobble by a
    // millisecond either way.
    {
        const Settings s = normalized(Settings{});
        check(s.holdBreakCps == kVanillaHoldBreakCps, "hold mining defaults to the tick rate");

        Limiter limiter;
        const int admitted = countAdmitted(limiter, Action::HoldBreak, s, 0, 50, 200);
        check(admitted == 200, "a clean 20 Hz hold-mine cadence is never dropped");

        Limiter wobbly;
        int wobblyAdmitted = 0;
        std::uint64_t t = 0;
        for (int i = 0; i < 200; ++i) {
            t += (i % 3 == 0) ? 49 : ((i % 3 == 1) ? 51 : 50);
            if (wobbly.admit(Action::HoldBreak, t, s, static_cast<std::uint32_t>(i))) ++wobblyAdmitted;
        }
        check(wobblyAdmitted == 200, "a +/-1 ms tick jitter is never dropped either");
    }

    // Lowering it must still measurably slow mining down.
    {
        Settings s = normalized(Settings{});
        s.holdBreakCps = 10;
        Limiter limiter;
        const int admitted = countAdmitted(limiter, Action::HoldBreak, s, 0, 50, 200);
        check(admitted == 100, "10 CPS halves a 20 Hz hold-mine cadence");
    }

    // Clicks get no slack: the ceiling is exact.
    {
        Settings s = normalized(Settings{});
        s.attackCps = 20;
        s.jitterPercent = 0;
        Limiter limiter;
        check(limiter.admit(Action::Attack, 0, s, 0), "attack at t=0");
        check(!limiter.admit(Action::Attack, 49, s, 0), "no slack is granted to a real click");
        check(limiter.admit(Action::Attack, 50, s, 0), "attack at exactly the gap");
    }

    // --- reset ---------------------------------------------------------------
    {
        Settings s = normalized(Settings{});
        Limiter limiter;
        limiter.admit(Action::Attack, 1000, s, 0);
        check(limiter.nextAllowedMs(Action::Attack) > 1000, "a gap is pending");
        check(limiter.admitted(Action::Attack) == 1, "and counted");
        limiter.reset();
        check(limiter.nextAllowedMs(Action::Attack) == 0, "reset clears the pending gap");
        check(limiter.admitted(Action::Attack) == 0 && limiter.dropped(Action::Attack) == 0,
              "reset clears the counters");
        check(limiter.admit(Action::Attack, 0, s, 0), "a reset limiter admits at t=0 again");
    }

    // --- normalisation -------------------------------------------------------
    {
        Settings wild;
        wild.attackCps = 99999;
        wild.useCps = -3;
        wild.breakCps = 0;
        wild.holdBreakCps = 1000;
        wild.jitterPercent = 500;
        const Settings clamped = normalized(wild);
        check(clamped.attackCps == kMaxCps, "an absurd CPS is clamped to the slider maximum");
        check(clamped.useCps == kMinCps, "a negative CPS is clamped to the slider minimum");
        check(clamped.breakCps == kMinCps, "a zero CPS is clamped up, not read as unlimited");
        check(clamped.holdBreakCps == kMaxCps, "the hold-mining rate is clamped too");
        check(clamped.jitterPercent == kMaxJitterPercent, "jitter is clamped to 100%");
        check(intervalMs(clamped.attackCps, clamped.jitterPercent, 7) > 0,
              "clamped settings still produce a usable gap");
    }

    // The CPS values must survive their toggle being switched off, or turning a
    // category back on would silently reset the rate the player chose.
    {
        Settings s;
        s.attackCps = 7;
        s.attackLimit = false;
        Settings round = normalized(s);
        check(round.attackCps == 7, "a disabled category keeps its configured CPS");
        check(cpsFor(Action::Attack, round) == 0, "but reports unlimited while disabled");
        round.attackLimit = true;
        check(cpsFor(Action::Attack, round) == 7, "re-enabling restores the same CPS");
    }

    // --- packed settings hand-off --------------------------------------------
    {
        Settings s;
        s.attackLimit = false;
        s.attackCps = 30;
        s.useCps = 1;
        s.breakLimit = false;
        s.breakCps = 17;
        s.holdBreakCps = 20;
        s.jitterPercent = 100;
        check(unpack(pack(s)) == normalized(s), "pack/unpack round-trips every field");

        Settings other;
        other.attackCps = 12345;   // out of range on purpose
        other.jitterPercent = -9;  // out of range on purpose
        check(unpack(pack(other)) == normalized(other), "packing normalises first");

        const std::uint32_t baseline = pack(Settings{});
        Settings toggledOff = Settings{};
        toggledOff.attackLimit = false;
        Settings faster = Settings{};
        faster.useCps = 16;
        Settings moreJitter = Settings{};
        moreJitter.jitterPercent = 26;
        check(pack(toggledOff) != baseline, "a single toggle changes the packed word");
        check(pack(faster) != baseline, "a single CPS change alters the packed word");
        check(pack(moreJitter) != baseline, "a single jitter change alters the packed word");
    }

    // --- jitter generator -----------------------------------------------------
    {
        Xorshift32 a(1234);
        Xorshift32 b(1234);
        check(a.next() == b.next(), "the same seed gives the same sequence");
        Xorshift32 c(1);
        bool varies = false;
        std::uint32_t previous = c.next();
        for (int i = 0; i < 64; ++i) {
            const std::uint32_t value = c.next();
            if (value != previous) varies = true;
            previous = value;
        }
        check(varies, "the sequence is not stuck");
        Xorshift32 zeroSeed(0);
        check(zeroSeed.next() != 0, "a zero seed does not lock the generator at zero");
    }

    std::printf("\n");
    if (g_failures == 0) {
        std::printf("click limiter logic: all checks passed\n");
        return 0;
    }
    std::printf("click limiter logic: %d check(s) FAILED\n", g_failures);
    return 1;
}
