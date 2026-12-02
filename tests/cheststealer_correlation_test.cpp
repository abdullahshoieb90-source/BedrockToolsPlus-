#include "modules/misc/cheststealer_correlation.hpp"
#include <cassert>
#include <iostream>

using namespace cheststealer;

int main() {
    Correlation c;
    assert(!c.begin(0, 1)); assert(!c.begin(1, 0));
    assert(c.begin(7, 2)); assert(!c.begin(7, 3));
    assert(c.record(-3)); assert(c.record(-5)); assert(c.record(-7));
    assert(c.finishCapture(true));
    c.response(8, 2, -3, ServerResult::Accepted);
    c.response(7, 1, -3, ServerResult::Accepted);
    c.response(7, 2, -9, ServerResult::Accepted);
    assert(c.state() == CorrelationState::Awaiting);
    c.response(7, 2, -5, ServerResult::Accepted);
    c.response(7, 2, -3, ServerResult::Accepted);
    assert(c.state() == CorrelationState::Awaiting);
    assert(!c.verifyTransfer(true));
    c.response(7, 2, -7, ServerResult::Accepted);
    assert(c.state() == CorrelationState::VerifyTransfer);
    assert(c.verifyTransfer(true) && c.state() == CorrelationState::Accepted);

    c.reset(); assert(c.begin(7, 3)); assert(c.record(-3)); assert(c.record(-5));
    assert(c.finishCapture(true));
    c.response(7, 3, -3, ServerResult::Accepted);
    c.response(7, 3, -5, ServerResult::Accepted);
    assert(c.state() == CorrelationState::VerifyTransfer);
    c.response(7, 3, -3, ServerResult::Rejected);
    assert(c.state() == CorrelationState::Failed && !c.verifyTransfer(true));

    c.reset(); assert(c.begin(8, 3)); assert(c.record(-3)); assert(c.record(-5));
    assert(c.finishCapture(true)); c.response(8, 3, -5, ServerResult::Accepted);
    c.response(8, 3, -3, ServerResult::Rejected);
    assert(c.state() == CorrelationState::Failed && !c.verifyTransfer(true));
    c.reset(); assert(c.begin(8, 4)); assert(c.record(-3)); assert(c.finishCapture(true));
    c.response(8, 4, -3, ServerResult::Unknown); assert(c.state() == CorrelationState::Failed);
    c.reset(); assert(c.begin(8, 5)); assert(c.record(-3)); assert(c.record(-5));
    assert(c.finishCapture(true)); c.response(8, 5, -3, ServerResult::Accepted);
    c.response(8, 5, -3, ServerResult::Accepted); assert(c.state() == CorrelationState::Failed);
    c.reset(); assert(c.begin(8, 6)); assert(c.record(-3)); assert(!c.record(-3));
    assert(c.state() == CorrelationState::Failed);
    c.reset(); assert(c.begin(8, 7)); assert(!c.record(0));
    c.reset(); assert(c.begin(8, 8)); assert(!c.finishCapture(true));
    c.reset(); assert(c.begin(8, 9)); assert(c.record(-3)); assert(!c.finishCapture(false));
    c.reset(); assert(c.begin(8, 10)); assert(c.record(-3)); assert(c.finishCapture(true));
    c.response(8, 10, -3, ServerResult::Accepted); assert(!c.verifyTransfer(false));
    assert(c.state() == CorrelationState::Failed);
    c.reset(); assert(c.begin(8, 11));
    for (int i = 1; i <= static_cast<int>(Correlation::maxRequests); ++i) assert(c.record(-i));
    assert(!c.record(-1000) && c.state() == CorrelationState::Failed);
    std::cout << "ChestStealer correlation tests passed\n";
}
