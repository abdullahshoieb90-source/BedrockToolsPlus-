#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace cheststealer {

// Pure host-side aggregation, not a packet parser or Android hook. A verified
// adapter must prove that it captured *all and only* request IDs belonging to
// an operation, that response events are authentic and scoped to the same
// connection, and that IDs cannot be reused while old responses are in flight.
// All methods must be serialized. Responses arriving during capture must be
// queued and delivered only after finishCapture() succeeds.
enum class CorrelationState { Idle, Capturing, Awaiting, VerifyTransfer, Accepted, Failed };
enum class ServerResult { Accepted, Rejected, Unknown };

class Correlation {
public:
    static constexpr std::size_t maxRequests = 54;
    CorrelationState state() const noexcept { return mState; }
    void reset() noexcept { mState = CorrelationState::Idle; mCount = mOutstanding = 0; mSession = mSequence = 0; }
    bool begin(std::uint64_t session, std::uint64_t sequence) noexcept {
        // Do not overwrite an in-flight operation.
        if (mState != CorrelationState::Idle || !session || !sequence) return false;
        mSession = session; mSequence = sequence;
        mCount = mOutstanding = 0; mState = CorrelationState::Capturing;
        return true;
    }
    // Zero is not accepted as an ID here. Platform must establish validity;
    // negative raw request IDs are allowed. Duplicate IDs mean capture ambiguity.
    bool record(std::int32_t id) noexcept {
        if (mState != CorrelationState::Capturing) return false;
        if (!id || mCount == maxRequests) { mState = CorrelationState::Failed; return false; }
        for (std::size_t i = 0; i < mCount; ++i)
            if (mEntries[i].id == id) { mState = CorrelationState::Failed; return false; }
        mEntries[mCount++] = {id, false};
        return true;
    }
    bool finishCapture(bool captureProvenComplete) noexcept {
        if (mState != CorrelationState::Capturing) return false;
        if (!captureProvenComplete || !mCount) { mState = CorrelationState::Failed; return false; }
        mOutstanding = mCount; mState = CorrelationState::Awaiting; return true;
    }
    // Unrelated responses are ignored; any duplicate for a tracked ID is
    // ambiguous and fails closed. Wrong-session and wrong-operation responses
    // cannot complete the operation.
    void response(std::uint64_t session, std::uint64_t sequence,
                  std::int32_t id, ServerResult result) noexcept {
        if ((mState != CorrelationState::Awaiting && mState != CorrelationState::VerifyTransfer) ||
            session != mSession || sequence != mSequence) return;
        for (std::size_t i = 0; i < mCount; ++i) {
            auto& entry = mEntries[i];
            if (entry.id != id) continue;
            if (entry.seen || result != ServerResult::Accepted) { mState = CorrelationState::Failed; return; }
            entry.seen = true;
            if (--mOutstanding == 0) mState = CorrelationState::VerifyTransfer;
            return;
        }
    }
    // Must inspect authoritative final inventory/chest state, not predicted
    // slots. A boolean is valid only if a future adapter establishes this.
    bool verifyTransfer(bool completeAndAuthoritative) noexcept {
        if (mState != CorrelationState::VerifyTransfer) return false;
        mState = completeAndAuthoritative ? CorrelationState::Accepted : CorrelationState::Failed;
        return completeAndAuthoritative;
    }
    void abort() noexcept { mState = CorrelationState::Failed; }
private:
    struct Entry { std::int32_t id = 0; bool seen = false; };
    std::array<Entry, maxRequests> mEntries{};
    std::size_t mCount = 0, mOutstanding = 0;
    std::uint64_t mSession = 0, mSequence = 0;
    CorrelationState mState = CorrelationState::Idle;
};

} // namespace cheststealer
