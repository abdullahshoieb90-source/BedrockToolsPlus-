#pragma once

// Host-side safety policy only. This does not inspect Minecraft, install hooks,
// send inventory requests or register a module. All calls must be serialized.
#include <cstdint>

namespace cheststealer {

enum class Phase { Stopped, Ready, AwaitConfirmation, Finished };
enum class Confirmation { None, Accepted, Rejected, Unknown };

// All identities are nonzero generations, never raw pointers. A session must
// change when the world, player or container is closed, replaced or reopened.
struct Snapshot {
    std::uint64_t nowMs = 0;
    std::uint64_t session = 0;
    bool enabled = false;
    bool buildVerified = false;
    bool chestVerified = false;
    bool inputIdle = false;
    bool cursorEmpty = false;
    bool slotsKnown = false;
    bool serverSyncVerified = false;
    bool inventoryHasCapacity = false;
    // A candidate must be in the positively verified chest collection, and must
    // have room in the destination for its entire stack. -1 means no candidate.
    int sourceSlot = -1;
    int chestSize = 0;
    bool chestEmpty = false;
};

struct Request {
    int sourceSlot = -1;
    std::uint64_t session = 0;
    std::uint64_t sequence = 0;
    explicit operator bool() const noexcept { return sequence != 0; }
};

class Policy {
public:
    static constexpr std::uint64_t delayMs = 150;
    static constexpr std::uint64_t confirmationTimeoutMs = 5000;
    Phase phase() const noexcept { return mPhase; }

    // A fresh, positively identified screen-open event is required after a stop.
    bool open(const Snapshot& s) noexcept {
        stop();
        if (!safe(s)) return false;
        mSession = s.session;
        mLastTime = s.nowMs;
        mLastAction = s.nowMs;
        mPhase = Phase::Ready;
        return true;
    }

    void stop() noexcept { mPhase = Phase::Stopped; mSession = 0; mPending = 0; }

    Request tick(const Snapshot& s) noexcept {
        if (!check(s)) return {};
        if (mPhase == Phase::AwaitConfirmation) {
            if (s.nowMs - mLastAction >= confirmationTimeoutMs) stop();
            return {};
        }
        if (mPhase != Phase::Ready) return {};
        if (s.chestEmpty) { mPhase = Phase::Finished; return {}; }
        if (!s.inventoryHasCapacity) { stop(); return {}; }
        if (s.sourceSlot < 0 || s.sourceSlot >= s.chestSize) { stop(); return {}; }
        if (s.nowMs - mLastAction < delayMs) return {};
        // Epochs do not reset on screen close, preventing old confirmations
        // from matching a new screen even if the source index is reused.
        if (++mSequence == 0) ++mSequence;
        mPending = mSequence;
        mLastAction = s.nowMs;
        mPhase = Phase::AwaitConfirmation;
        return {s.sourceSlot, s.session, mPending};
    }

    // Accepted must be an authoritative acknowledgement of THIS request, not a
    // local optimistic change or merely a successful function return. A source
    // unable to establish this must report Unknown; do not retry on failure.
    void confirm(const Snapshot& s, std::uint64_t sequence, Confirmation result) noexcept {
        if (!check(s) || mPhase != Phase::AwaitConfirmation) return;
        if (sequence != mPending) return;
        if (s.nowMs - mLastAction >= confirmationTimeoutMs || result == Confirmation::Rejected ||
            result == Confirmation::Unknown) { stop(); return; }
        if (result == Confirmation::Accepted) { mPending = 0; mPhase = Phase::Ready; }
    }

    void requestFailed() noexcept { stop(); }

private:
    static bool safe(const Snapshot& s) noexcept {
        return s.enabled && s.buildVerified && s.chestVerified && s.inputIdle &&
               s.cursorEmpty && s.slotsKnown && s.serverSyncVerified && s.session != 0 &&
               s.chestSize > 0 && s.chestSize <= 54;
    }
    bool check(const Snapshot& s) noexcept {
        if (mPhase == Phase::Stopped) return false;
        if (!safe(s) || s.session != mSession || s.nowMs < mLastTime) { stop(); return false; }
        mLastTime = s.nowMs;
        return true;
    }
    Phase mPhase = Phase::Stopped;
    std::uint64_t mSession = 0, mSequence = 0, mPending = 0, mLastTime = 0, mLastAction = 0;
};

} // namespace cheststealer
