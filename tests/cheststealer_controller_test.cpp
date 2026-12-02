#include "modules/misc/cheststealer_controller.hpp"
#include <cassert>
#include <iostream>
#include <vector>

using namespace cheststealer;

struct FakePlatform final : Platform {
    Frame frame{};
    bool canObserve = true;
    bool canSubmit = true;
    bool captureComplete = true;
    bool verified = true;
    int verificationCalls = 0;
    std::vector<Request> requests;
    int observations = 0;
    bool observe(Frame& out) noexcept override {
        ++observations;
        if (!canObserve) return false;
        out = frame;
        return true;
    }
    bool submit(const Request& req, const Frame&, Correlation& corr) noexcept override {
        if (!canSubmit) return false;
        requests.push_back(req);
        return corr.record(-3) && corr.record(-5) && corr.finishCapture(captureComplete);
    }
    bool verifyTransfer(const Request&, const Frame&, const Frame&) noexcept override {
        ++verificationCalls;
        return verified;
    }
};

// Single-entry packet; real adapters must deliver all entries together.
static void respond(Controller& c, std::uint64_t session, std::uint64_t sequence,
                    std::int32_t id, ServerResult result) {
    const Response packet[] = {{session, sequence, id, result}};
    c.responses(packet);
}

int main() {
    FakePlatform p;
    p.frame.safety = {1000, 7, true, true, true, true, true, true, true, false, -1, 27, false};
    p.frame.chestSlots = 27;
    p.frame.inventorySlots = 36;
    auto empty = Slot{Slot::State::Empty, 0, 0, 0};
    p.frame.chest.fill(empty);
    p.frame.inventory.fill(empty);
    p.frame.chest[4] = {Slot::State::Occupied, 1, 12, 64, Slot::Takeability::Allowed};
    Controller c(p);
    assert(c.open() && c.phase() == Phase::Ready);
    c.tick(); assert(p.requests.empty());
    p.frame.safety.nowMs += Policy::delayMs;
    c.tick(); assert(p.requests.size() == 1 && p.requests.back().sourceSlot == 4);
    auto first = p.requests.back();
    c.tick(); assert(p.requests.size() == 1);
    respond(c, first.session, first.sequence + 1, -3, ServerResult::Accepted);
    respond(c, first.session + 1, first.sequence, -3, ServerResult::Accepted);
    assert(c.phase() == Phase::AwaitConfirmation);
    respond(c, first.session, first.sequence, -99, ServerResult::Accepted);
    assert(c.phase() == Phase::AwaitConfirmation);
    p.frame.chest[4] = empty;
    p.frame.chest[5] = {Slot::State::Occupied, 2, 2, 64, Slot::Takeability::Allowed};
    respond(c, first.session, first.sequence, -3, ServerResult::Accepted);
    assert(c.phase() == Phase::AwaitConfirmation && p.verificationCalls == 0);
    respond(c, first.session, first.sequence, -5, ServerResult::Accepted);
    assert(c.phase() == Phase::Ready && p.verificationCalls == 1);
    p.frame.safety.nowMs += Policy::delayMs;
    c.tick(); assert(p.requests.size() == 2 && p.requests.back().sourceSlot == 5);
    auto second = p.requests.back();
    respond(c, second.session, second.sequence, -3, ServerResult::Rejected);
    assert(c.phase() == Phase::Stopped);
    c.tick(); assert(p.requests.size() == 2); // no automatic retry
    assert(!c.open()); // reopening the same screen cannot retry
    p.frame.safety.session = first.session - 1;
    assert(!c.open()); // old generation is rejected too
    p.frame.safety.session = first.session + 1;
    assert(c.open());
    p.frame.safety.nowMs += Policy::delayMs;
    c.tick(); assert(p.requests.size() == 3);
    auto third = p.requests.back();
    respond(c, first.session, first.sequence, -3, ServerResult::Accepted);
    assert(c.phase() == Phase::AwaitConfirmation);
    p.frame.safety.nowMs += Policy::confirmationTimeoutMs;
    respond(c, third.session, third.sequence, -3, ServerResult::Accepted);
    assert(c.phase() == Phase::Stopped);

    p.frame.safety.session++;
    assert(c.open()); p.frame.safety.inputIdle = false; c.tick();
    assert(c.phase() == Phase::Stopped);
    p.frame.safety.inputIdle = true;
    p.frame.chest[5] = empty;
    p.frame.safety.session++;
    assert(c.open()); c.tick(); assert(c.phase() == Phase::Finished);
    p.frame.chest[5] = {Slot::State::Occupied, 2, 2, 64, Slot::Takeability::Allowed};
    p.frame.inventory.fill({Slot::State::Occupied, 3, 64, 64});
    p.frame.safety.session++;
    assert(c.open()); c.tick(); assert(c.phase() == Phase::Stopped);
    p.frame.inventory[0] = empty; p.frame.inventory[35] = {};
    p.frame.safety.session++;
    assert(!c.open() && c.phase() == Phase::Stopped);
    p.frame.inventory[35] = empty;
    assert(!c.open()); // failed validation consumed the screen generation
    p.frame.safety.session++;
    assert(c.open()); p.canSubmit = false; p.frame.safety.nowMs += Policy::delayMs;
    c.tick(); assert(c.phase() == Phase::Stopped && p.requests.size() == 3);
    p.canSubmit = true; p.frame.safety.session++; assert(c.open()); p.canObserve = false;
    c.tick(); assert(c.phase() == Phase::Stopped);
    p.canObserve = true; p.frame.chestSlots = 28; p.frame.safety.session++;
    assert(!c.open());

    p.frame.chestSlots = 27; p.frame.safety.session++;
    p.captureComplete = false; assert(c.open());
    p.frame.safety.nowMs += Policy::delayMs; c.tick();
    assert(c.phase() == Phase::Stopped); // a missing ID cannot be accepted
    p.captureComplete = true; p.frame.safety.session++; p.verified = false;
    assert(c.open()); p.frame.safety.nowMs += Policy::delayMs; c.tick();
    auto partial = p.requests.back();
    respond(c, partial.session, partial.sequence, -3, ServerResult::Accepted);
    respond(c, partial.session, partial.sequence, -5, ServerResult::Accepted);
    assert(c.phase() == Phase::Stopped); // accepted requests, incomplete move

    p.verified = true; p.frame.safety.session++; assert(c.open());
    p.frame.safety.nowMs += Policy::delayMs; c.tick();
    auto changed = p.requests.back(); p.frame.safety.session++;
    respond(c, changed.session, changed.sequence, -3, ServerResult::Accepted);
    assert(c.phase() == Phase::Stopped); // even a stale response checks context
    p.frame.safety.session++; assert(c.open());
    p.frame.safety.nowMs += Policy::delayMs; c.tick();
    auto batchReq = p.requests.back();
    const int beforeVerify = p.verificationCalls;
    const Response contradictory[] = {
        {batchReq.session, batchReq.sequence, -3, ServerResult::Accepted},
        {batchReq.session, batchReq.sequence, -5, ServerResult::Accepted},
        {batchReq.session, batchReq.sequence, -3, ServerResult::Rejected},
    };
    c.responses(contradictory);
    assert(c.phase() == Phase::Stopped && p.verificationCalls == beforeVerify);

    p.frame.safety.session++; assert(c.open());
    p.frame.safety.nowMs += Policy::delayMs; c.tick();
    batchReq = p.requests.back();
    const Response valid[] = {
        {batchReq.session, batchReq.sequence, -5, ServerResult::Accepted},
        {batchReq.session, batchReq.sequence, -3, ServerResult::Accepted},
        {batchReq.session, batchReq.sequence, -99, ServerResult::Rejected},
    };
    c.responses(valid);
    assert(c.phase() == Phase::Ready && p.verificationCalls == beforeVerify + 1);
    p.frame.safety.session++; assert(c.open());
    p.frame.safety.nowMs += Policy::delayMs; c.tick();
    std::vector<Response> oversized(Controller::maxResponseBatch + 1);
    c.responses(oversized);
    assert(c.phase() == Phase::Stopped && p.verificationCalls == beforeVerify + 1);

    FakePlatform overflow = p;
    overflow.frame.safety.session = UINT64_MAX;
    Controller limit(overflow);
    assert(limit.open());
    limit.close();
    overflow.frame.safety.session = 1;
    assert(!limit.open()); // counter wrap does not revive old generations
    std::cout << "ChestStealer controller tests passed\n";
}
