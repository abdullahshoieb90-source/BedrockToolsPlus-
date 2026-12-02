#pragma once

// Platform-independent controller only. No game hooks, input injection or
// network operations are installed by this file.
#include <cstdint>

namespace autofishing {

enum class HookState { Unknown, Absent, Owned, Other };
enum class Phase { Off, Waiting, ReelDelay, AwaitReel, RecastDelay, AwaitCast };
enum class Action { None, Reel, Cast };

struct Observation {
    std::uint64_t nowMs = 0;
    bool enabled = false;
    bool inGameplay = false;
    // True only when the selected main-hand item is a usable fishing rod,
    // including a validated durability safety margin.
    bool rodVerified = false;
    // True only when the native input path has been validated for this build.
    bool inputPathVerified = false;
    // The caller must establish ownership, not merely proximity.
    HookState hook = HookState::Unknown;
    std::uint64_t hookId = 0;
};

class Controller {
public:
    static constexpr std::uint64_t reelDelayMs = 150;
    static constexpr std::uint64_t recastDelayMs = 500;
    static constexpr std::uint64_t biteExpiryMs = 900;
    static constexpr std::uint64_t recastExpiryMs = 2500;
    static constexpr std::uint64_t confirmationTimeoutMs = 5000;

    // All methods must be called serially by one owner thread. An adapter that
    // receives events on other threads must enqueue them with their epoch.
    Phase phase() const noexcept { return mPhase; }
    std::uint64_t epoch() const noexcept { return mEpoch; }
    void reset() noexcept { mPhase = Phase::Off; mHookId = 0; mSince = 0; mLastTime = 0; }

    // Arming always requires an already cast, positively identified own hook.
    // Returns false if any required evidence is missing.
    bool arm(const Observation& o) noexcept {
        reset();
        if (!safe(o) || o.hook != HookState::Owned || o.hookId == 0) return false;
        advanceEpoch();
        mPhase = Phase::Waiting;
        mHookId = o.hookId;
        mSince = mLastTime = o.nowMs;
        return true;
    }

    // Capture epoch AND the monotonic observation time when an event arrives,
    // not when the queue is drained. Reject future, pre-arm and stale events;
    // the bite window and delay start at observation, not queue consumption.
    void onBite(const Observation& o, std::uint64_t eventHookId,
                std::uint64_t eventEpoch, std::uint64_t observedAtMs) noexcept {
        if (!check(o)) return;
        if (mPhase != Phase::Waiting || eventEpoch != mEpoch ||
            o.hook != HookState::Owned || o.hookId != mHookId || eventHookId != mHookId ||
            observedAtMs < mSince || observedAtMs > o.nowMs ||
            o.nowMs - observedAtMs >= biteExpiryMs) return;
        mPhase = Phase::ReelDelay;
        mSince = observedAtMs;
    }

    // Each returned action is issued at most once. A request is not a server
    // acknowledgement: subsequent observed hook state must confirm it.
    Action tick(const Observation& o) noexcept {
        if (!check(o)) return Action::None;
        const auto elapsed = o.nowMs - mSince;
        switch (mPhase) {
        case Phase::Waiting:
            if (o.hook != HookState::Owned || o.hookId != mHookId) reset();
            break;
        case Phase::ReelDelay:
            if (elapsed >= biteExpiryMs || o.hook != HookState::Owned || o.hookId != mHookId) { reset(); break; }
            if (elapsed >= reelDelayMs) {
                mPhase = Phase::AwaitReel; mSince = o.nowMs;
                return Action::Reel;
            }
            break;
        case Phase::AwaitReel:
            if (elapsed >= confirmationTimeoutMs) { reset(); break; }
            if (o.hook == HookState::Absent) { mPhase = Phase::RecastDelay; mSince = o.nowMs; }
            else if (o.hook != HookState::Owned || o.hookId != mHookId) reset();
            break;
        case Phase::RecastDelay:
            if (elapsed >= recastExpiryMs || o.hook != HookState::Absent) { reset(); break; }
            if (elapsed >= recastDelayMs) {
                mPhase = Phase::AwaitCast; mSince = o.nowMs;
                return Action::Cast;
            }
            break;
        case Phase::AwaitCast:
            if (elapsed >= confirmationTimeoutMs) { reset(); break; }
            if (o.hook == HookState::Owned && o.hookId != 0 && o.hookId != mHookId) {
                advanceEpoch(); mHookId = o.hookId; mPhase = Phase::Waiting; mSince = o.nowMs;
            } else if (o.hook != HookState::Absent) reset();
            break;
        case Phase::Off: break;
        }
        return Action::None;
    }

    // Immediately disarm if the platform could not send a requested action.
    void inputFailed() noexcept { reset(); }

private:
    void advanceEpoch() noexcept { if (++mEpoch == 0) ++mEpoch; }
    static bool safe(const Observation& o) noexcept {
        return o.enabled && o.inGameplay && o.rodVerified && o.inputPathVerified &&
               o.hook != HookState::Unknown && o.hook != HookState::Other;
    }
    bool check(const Observation& o) noexcept {
        if (mPhase == Phase::Off) return false;
        if (!safe(o) || o.nowMs < mLastTime) { reset(); return false; }
        mLastTime = o.nowMs;
        return true;
    }
    Phase mPhase = Phase::Off;
    std::uint64_t mHookId = 0, mSince = 0, mLastTime = 0, mEpoch = 0;
};

} // namespace autofishing
