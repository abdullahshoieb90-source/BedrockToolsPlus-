// Unit tests for the shared armor ledger (src/core/ArmorLedger.cpp).
//
// The ledger is the only thing standing between Chest Stealer and Auto Armor
// passing the same helmet back and forth forever: Chest Stealer takes a piece
// out of a container, Auto Armor hands it back because it is beaten by what
// the player wears, and without a record Chest Stealer takes it straight back.
//
// It also answers the question the default disposal scope asks - "did this
// piece arrive during this container visit, or was it already in the player's
// bag?" - because armor the player gathered earlier must never be given away.
//
// Build and run standalone:
//     g++ -std=c++20 -Wall -Wextra -pthread -I src -I include \\
//         tests/armorledger_test.cpp src/core/ArmorLedger.cpp -o /tmp/armorledger_test
//     /tmp/armorledger_test

#include <bedrocktools/sdk/ArmorLedger.hpp>

#include <cstdio>
#include <string>
#include <thread>
#include <vector>

namespace ledger = bedrocktools::sdk::armorledger;

namespace {

int g_failures = 0;

void check(bool condition, const char* what) {
    if (condition) std::printf("  ok   %s\n", what);
    else { std::printf("  FAIL %s\n", what); ++g_failures; }
}

// A fresh ledger knows nothing, which is what makes "not in scope" the safe
// default: an unknown piece is never given away.
void testEmptyLedgerKnowsNothing() {
    std::printf("an empty ledger\n");
    ledger::clearSession();

    check(!ledger::arrivedThisSession("diamond_helmet", 0), "nothing has arrived");
    check(!ledger::wasDisposed("diamond_helmet", 0), "nothing was handed back");
    const ledger::Counts counts = ledger::counts();
    check(counts.arrived == 0 && counts.disposed == 0, "both sides are empty");
    check(!counts.overflowed, "and it did not overflow");
}

// The two questions are independent: arriving is not disposing.
void testArrivedAndDisposedAreSeparate() {
    std::printf("arrived and disposed are different questions\n");
    ledger::clearSession();

    ledger::recordArrived("iron_chestplate", 12);
    check(ledger::arrivedThisSession("iron_chestplate", 12), "the piece arrived");
    check(!ledger::wasDisposed("iron_chestplate", 12), "but was not handed back");

    ledger::recordDisposed("iron_chestplate", 12);
    check(ledger::wasDisposed("iron_chestplate", 12), "now it was handed back");
    check(ledger::arrivedThisSession("iron_chestplate", 12), "and it still counts as arrived");
}

// The damage value is part of the identity: a worn-out helmet and a fresh one
// are different pieces, and handing one back must not free the other.
void testDamageIsPartOfTheIdentity() {
    std::printf("damage distinguishes two copies of the same item\n");
    ledger::clearSession();

    ledger::recordArrived("diamond_helmet", 0);
    check(ledger::arrivedThisSession("diamond_helmet", 0), "the fresh helmet arrived");
    check(!ledger::arrivedThisSession("diamond_helmet", 200), "the worn one did not");

    ledger::recordDisposed("diamond_helmet", 200);
    check(ledger::wasDisposed("diamond_helmet", 200), "the worn one was handed back");
    check(!ledger::wasDisposed("diamond_helmet", 0), "the fresh one was not");
}

// Recording the same piece twice is not an error and does not grow the list:
// the ledger answers "was it seen", not "how many".
void testRecordingTwiceIsIdempotent() {
    std::printf("recording the same piece twice\n");
    ledger::clearSession();

    ledger::recordArrived("gold_boots", 3);
    ledger::recordArrived("gold_boots", 3);
    ledger::recordArrived("gold_boots", 3);
    check(ledger::counts().arrived == 1, "it is stored once");
    check(ledger::arrivedThisSession("gold_boots", 3), "and still answers yes");
}

// An empty name is not an identity; it must not be stored, or everything with
// an unreadable name would match everything else.
void testEmptyNameIsNotRecorded() {
    std::printf("a piece with no readable name\n");
    ledger::clearSession();

    ledger::recordArrived("", 0);
    ledger::recordDisposed("", 0);
    check(ledger::counts().arrived == 0, "nothing was recorded as arrived");
    check(ledger::counts().disposed == 0, "nothing was recorded as disposed");
    check(!ledger::arrivedThisSession("", 0), "and the empty name matches nothing");
}

// A session is one container visit. What the previous visit saw must not make
// a piece disposable in the next one.
void testClearSessionForgetsEverything() {
    std::printf("the next container visit\n");
    ledger::clearSession();

    ledger::recordArrived("netherite_boots", 0);
    ledger::recordDisposed("leather_cap", 5);
    check(ledger::arrivedThisSession("netherite_boots", 0), "recorded during the visit");

    ledger::clearSession();
    check(!ledger::arrivedThisSession("netherite_boots", 0), "forgotten on the next visit");
    check(!ledger::wasDisposed("leather_cap", 5), "and so is the disposal");
    check(ledger::counts().arrived == 0 && ledger::counts().disposed == 0, "both lists are empty");
}

// A visit that moves an absurd amount of armor stops recording rather than
// growing without bound. The piece that did not fit is simply unknown, and an
// unknown piece is never in scope - so the overflow fails towards keeping it.
void testOverflowStopsRecordingAndIsReported() {
    std::printf("more pieces than the ledger tracks\n");
    ledger::clearSession();

    for (std::size_t i = 0; i < ledger::kMaxTrackedPieces; ++i) {
        ledger::recordArrived("iron_helmet", static_cast<int>(i));
    }
    check(ledger::counts().arrived == ledger::kMaxTrackedPieces, "the list filled up");
    check(!ledger::counts().overflowed, "and did not overflow yet");

    ledger::recordArrived("iron_helmet", 9999);
    check(ledger::counts().arrived == ledger::kMaxTrackedPieces, "the list did not grow");
    check(ledger::counts().overflowed, "the overflow is reported");
    check(!ledger::arrivedThisSession("iron_helmet", 9999),
          "the piece that did not fit is not in scope, so it is kept");
}

// Chest Stealer runs on the game update thread and Auto Armor from a container
// tick hook, so both can record at once. The ledger must not corrupt itself.
void testConcurrentRecordingIsSafe() {
    std::printf("both modules recording at the same time\n");
    ledger::clearSession();

    std::thread looter([] {
        for (int i = 0; i < 100; ++i) ledger::recordArrived("iron_helmet", i % 20);
    });
    std::thread disposer([] {
        for (int i = 0; i < 100; ++i) {
            ledger::recordDisposed("iron_boots", i % 20);
            (void)ledger::arrivedThisSession("iron_helmet", i % 20);
        }
    });
    looter.join();
    disposer.join();

    const ledger::Counts counts = ledger::counts();
    check(counts.arrived == 20, "every distinct arrival was recorded once");
    check(counts.disposed == 20, "every distinct disposal was recorded once");
}

} // namespace

int main() {
    std::printf("shared armor ledger\n");
    testEmptyLedgerKnowsNothing();
    testArrivedAndDisposedAreSeparate();
    testDamageIsPartOfTheIdentity();
    testRecordingTwiceIsIdempotent();
    testEmptyNameIsNotRecorded();
    testClearSessionForgetsEverything();
    testOverflowStopsRecordingAndIsReported();
    testConcurrentRecordingIsSafe();
    ledger::clearSession();

    if (g_failures != 0) {
        std::printf("\n%d check(s) failed\n", g_failures);
        return 1;
    }
    std::printf("\nall armor ledger checks passed\n");
    return 0;
}
