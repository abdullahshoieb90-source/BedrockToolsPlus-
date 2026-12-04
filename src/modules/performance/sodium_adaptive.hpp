#pragma once
// Pure frame-pacing and adaptive-quality logic for the Sodium module.
//
// Nothing in here touches game memory, hooks or the clock: the module feeds it
// elapsed time and measured frame rates, and it answers "how long should this
// frame wait" and "how far should quality be reduced right now". That keeps
// both host-testable (tests/sodium_adaptive_test.cpp) and makes the rules
// explicit:
//
//   * the frame cap only ever waits, it never speeds a frame up;
//   * the adaptive controller only ever makes the module draw less, and it
//     always returns to the player's own settings when the frame rate
//     recovers.

#include <algorithm>
#include <cmath>

namespace sodium {

// --- Frame cap --------------------------------------------------------------
// Seconds to wait before presenting the current frame so the frame rate does
// not exceed targetFps. The caller passes the time since the previous frame
// started.
//
// A cap of 0 (or less), a nonsensical target, or a frame that already took
// longer than the budget answers 0. An elapsed time of exactly 0 answers the
// whole budget; the module does not pace the very first frame, because there
// is no previous frame to measure against.
inline double frameWaitSeconds(int targetFps, double elapsedSeconds) {
    if (targetFps <= 0) return 0.0;
    if (!std::isfinite(elapsedSeconds) || elapsedSeconds < 0.0) return 0.0;
    const double budget = 1.0 / static_cast<double>(targetFps);
    const double remaining = budget - elapsedSeconds;
    return remaining > 0.0 ? remaining : 0.0;
}

// --- Per-frame entity budget ------------------------------------------------
// Once a frame has drawn this many actors, everything farther than
// kBudgetDistance blocks from the camera is skipped until the next frame. It
// is a safety valve for crowded scenes (mob farms, item floods): the actors
// that fill the screen are the ones close to the camera, so they survive.
inline constexpr float kBudgetDistance = 24.0f;

// --- Adaptive quality -------------------------------------------------------
// Quality levels; level 0 is the player's own settings.
inline constexpr int kAutoMaxLevel = 4;

// Share of the player's entity distance that is still drawn at each level.
inline constexpr float kAutoDistanceFactors[kAutoMaxLevel + 1] = {1.0f, 0.75f, 0.55f, 0.4f, 0.3f};

// The controller never draws fewer than this many blocks, whatever the level.
inline constexpr float kAutoMinDistance = 24.0f;

// From this level on the controller also applies an entity budget.
inline constexpr int kAutoBudgetLevel = 3;
inline constexpr int kAutoBudgetEntities = 48;

// Frame-rate band above the threshold in which the controller holds its
// level, so a frame rate hovering around the threshold cannot oscillate.
inline constexpr double kAutoHysteresis = 15.0;

// Consecutive seconds a frame rate has to stay on one side of the band
// before the level changes.
inline constexpr int kAutoSecondsToStep = 2;

struct AutoController {
    int level = 0;
    int lowSeconds = 0;
    int highSeconds = 0;

    // Feeds one second of measured frame rate and returns the new level.
    //
    //   below the threshold            step down (draw less) after
    //                                   kAutoSecondsToStep seconds in a row
    //   threshold .. threshold + band  hold
    //   above threshold + band         step up (draw more) after
    //                                   kAutoSecondsToStep seconds in a row
    //
    // An unusable measurement leaves the level alone.
    int update(double fps, int threshold) {
        if (!std::isfinite(fps) || fps <= 0.0 || threshold <= 0) return level;
        if (fps < static_cast<double>(threshold)) {
            highSeconds = 0;
            ++lowSeconds;
            if (lowSeconds >= kAutoSecondsToStep && level < kAutoMaxLevel) {
                ++level;
                lowSeconds = 0;
            }
        } else if (fps > static_cast<double>(threshold) + kAutoHysteresis) {
            lowSeconds = 0;
            ++highSeconds;
            if (highSeconds >= kAutoSecondsToStep && level > 0) {
                --level;
                highSeconds = 0;
            }
        } else {
            lowSeconds = 0;
            highSeconds = 0;
        }
        return level;
    }

    void reset() {
        level = 0;
        lowSeconds = 0;
        highSeconds = 0;
    }
};

// Distance limit for a level, given the player's own limit. 0 means "no
// limit beyond the player's own", which is what level 0 answers.
inline float autoDistanceCap(int level, float userDistance) {
    if (level <= 0 || !(userDistance > 0.0f)) return 0.0f;
    const int clamped = std::min(level, kAutoMaxLevel);
    const float scaled = userDistance * kAutoDistanceFactors[clamped];
    return std::max(scaled, std::min(userDistance, kAutoMinDistance));
}

// Entity budget for a level (0 = none).
inline int autoEntityBudget(int level) {
    return level >= kAutoBudgetLevel ? kAutoBudgetEntities : 0;
}

} // namespace sodium
