#pragma once

#include "autofishing_logic.hpp"

#include <cstdint>

// Runtime-independent orchestration only: this does not install any hook,
// read game memory or inject input. The eventual Android adapter must call
// these methods serially on its owner thread and supply verified observations.
namespace autofishing {

// Opaque, nonzero generations supplied by an adapter. They must change when
// a world/player or selected rod changes, even if an address/slot is reused.
struct SessionKey {
    std::uint64_t world = 0;
    std::uint64_t player = 0;
    std::uint64_t rod = 0;

    bool valid() const noexcept { return world != 0 && player != 0 && rod != 0; }
    bool operator==(const SessionKey& rhs) const noexcept {
        return world == rhs.world && player == rhs.player && rod == rhs.rod;
    }
};

struct BiteEvent {
    SessionKey session{};
    std::uint64_t hookId = 0;
    std::uint64_t epoch = 0;
    std::uint64_t observedAtMs = 0;
};

class Session {
public:
    Phase phase() const noexcept { return mController.phase(); }
    std::uint64_t epoch() const noexcept { return mController.epoch(); }

    // An explicit arm is required after any stop: never automatically resume
    // after a timeout, a world/rod change, or a failed input operation.
    bool arm(const SessionKey& key, const Observation& observation) noexcept {
        stop();
        if (!key.valid() || !mController.arm(observation)) return false;
        mKey = key;
        return true;
    }

    void stop() noexcept {
        mController.reset();
        mKey = {};
    }

    // The adapter must attach the key, epoch and timestamp when receiving the
    // event. A queued event must not be stamped when it is finally consumed.
    void onBite(const SessionKey& currentKey, const Observation& observation,
                const BiteEvent& event) noexcept {
        if (!checkSession(currentKey)) return;
        if (!(event.session == mKey)) return;
        mController.onBite(observation, event.hookId, event.epoch, event.observedAtMs);
        clearIfStopped();
    }

    // A non-None result is a one-shot request, not an acknowledgement. The
    // caller must execute immediately on the same owner thread, without keeping
    // pointers across ticks, and call inputFailed() if it could not send it.
    Action tick(const SessionKey& key, const Observation& observation) noexcept {
        if (!checkSession(key)) return Action::None;
        const Action action = mController.tick(observation);
        clearIfStopped();
        return action;
    }

    void inputFailed() noexcept { stop(); }

private:
    bool checkSession(const SessionKey& key) noexcept {
        if (mController.phase() == Phase::Off) return false;
        if (!key.valid() || !(key == mKey)) { stop(); return false; }
        return true;
    }
    void clearIfStopped() noexcept {
        if (mController.phase() == Phase::Off) mKey = {};
    }

    Controller mController{};
    SessionKey mKey{};
};

} // namespace autofishing
