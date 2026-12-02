#include "modules/misc/tradecycling_policy.hpp"

#include <atomic>
#include <cassert>
#include <iostream>
#include <thread>
#include <vector>

namespace tc = bedrocktools::tradecycling;

static tc::Evidence eligible() {
    return {true, true, true, true, true, true, false, true, true, true, true, true, 7, 42, 99};
}

int main() {
    auto e = eligible();
    assert(tc::evaluate(e) == tc::Decision::Allow);

    tc::Evidence absent{};
    assert(tc::evaluate(absent) == tc::Decision::UnknownState);
    e.hasTraded.reset();
    assert(tc::evaluate(e) == tc::Decision::UnknownState);
    e = eligible(); e.buildVerified = false;
    assert(tc::evaluate(e) == tc::Decision::UnsupportedBuild);
    e = eligible(); e.buildVerified.reset();
    assert(tc::evaluate(e) == tc::Decision::UnknownState);
    e = eligible(); e.localWorld = false;
    assert(tc::evaluate(e) == tc::Decision::NotLocalWorld);
    e = eligible(); e.singlePlayerSession.reset();
    assert(tc::evaluate(e) == tc::Decision::UnknownState);
    e = eligible(); e.singlePlayerSession = false;
    assert(tc::evaluate(e) == tc::Decision::NotSinglePlayer);
    e = eligible(); e.worldEpoch.reset();
    assert(tc::evaluate(e) == tc::Decision::UnknownState);
    e = eligible(); e.tradeSessionOpen = false;
    assert(tc::evaluate(e) == tc::Decision::NoTradeSession);
    e = eligible(); e.isVillager = false;
    assert(tc::evaluate(e) == tc::Decision::NotVillager);
    e = eligible(); e.villagerAvailable = false;
    assert(tc::evaluate(e) == tc::Decision::VillagerUnavailable);
    e = eligible(); e.hasTraded = true;
    assert(tc::evaluate(e) == tc::Decision::AlreadyTraded);
    e = eligible(); e.professionUnlocked = false;
    assert(tc::evaluate(e) == tc::Decision::ProfessionLocked);
    e = eligible(); e.professionUnlocked.reset();
    assert(tc::evaluate(e) == tc::Decision::UnknownState);
    // An unlocked profession never substitutes for independent trade history.
    e = eligible(); e.hasTraded = true; e.professionUnlocked = true;
    assert(tc::evaluate(e) == tc::Decision::AlreadyTraded);
    e = eligible(); e.hasWorkstation = false;
    assert(tc::evaluate(e) == tc::Decision::NoWorkstation);
    e = eligible(); e.tradeSlotsEmpty = false;
    assert(tc::evaluate(e) == tc::Decision::TradeSlotsOccupied);
    e = eligible(); e.cursorEmpty = false;
    assert(tc::evaluate(e) == tc::Decision::CursorOccupied);
    e = eligible(); e.transactionsSettled = false;
    assert(tc::evaluate(e) == tc::Decision::TransactionsPending);
    e = eligible(); e.cursorEmpty.reset();
    assert(tc::evaluate(e) == tc::Decision::UnknownState);
    e = eligible(); e.transactionsSettled.reset();
    assert(tc::evaluate(e) == tc::Decision::UnknownState);
    e = eligible(); e.merchantId.reset();
    assert(tc::evaluate(e) == tc::Decision::UnknownState);

    tc::PendingRequest pending;
    // Each absent fact fails closed at submission and at consumption. The
    // failed consumption drops the request rather than silently retrying it.
    std::optional<bool> tc::Evidence::* const boolFields[] = {
        &tc::Evidence::buildVerified, &tc::Evidence::localWorld, &tc::Evidence::singlePlayerSession,
        &tc::Evidence::tradeSessionOpen, &tc::Evidence::isVillager,
        &tc::Evidence::villagerAvailable, &tc::Evidence::hasTraded,
        &tc::Evidence::professionUnlocked, &tc::Evidence::hasWorkstation, &tc::Evidence::tradeSlotsEmpty,
        &tc::Evidence::cursorEmpty, &tc::Evidence::transactionsSettled,
    };
    // The fields themselves must be mutable; the pointer does not own them.
    for (auto field : boolFields) {
        e = eligible();
        (e.*field).reset();
        assert(tc::evaluate(e) == tc::Decision::UnknownState);
        assert(!pending.request(e));
        assert(pending.request(eligible()));
        assert(pending.consume(e) == tc::Decision::UnknownState);
        assert(!pending.pending());
    }
    std::optional<std::uint64_t> tc::Evidence::* const idFields[] = {
        &tc::Evidence::worldEpoch, &tc::Evidence::sessionId, &tc::Evidence::merchantId,
    };
    for (auto field : idFields) {
        e = eligible();
        (e.*field).reset();
        assert(tc::evaluate(e) == tc::Decision::UnknownState);
        assert(!pending.request(e));
        assert(pending.request(eligible()));
        assert(pending.consume(e) == tc::Decision::UnknownState);
        assert(!pending.pending());
    }
    // Every safety fact is checked again after queuing. In particular, a
    // target can disappear, change profession, or close while the UI waits.
    struct ChangedFact {
        std::optional<bool> tc::Evidence::* field;
        bool value;
        tc::Decision decision;
    };
    const ChangedFact changedFacts[] = {
        {&tc::Evidence::buildVerified, false, tc::Decision::UnsupportedBuild},
        {&tc::Evidence::localWorld, false, tc::Decision::NotLocalWorld},
        {&tc::Evidence::singlePlayerSession, false, tc::Decision::NotSinglePlayer},
        {&tc::Evidence::tradeSessionOpen, false, tc::Decision::NoTradeSession},
        {&tc::Evidence::isVillager, false, tc::Decision::NotVillager},
        {&tc::Evidence::villagerAvailable, false, tc::Decision::VillagerUnavailable},
        {&tc::Evidence::hasTraded, true, tc::Decision::AlreadyTraded},
        {&tc::Evidence::professionUnlocked, false, tc::Decision::ProfessionLocked},
        {&tc::Evidence::hasWorkstation, false, tc::Decision::NoWorkstation},
        {&tc::Evidence::tradeSlotsEmpty, false, tc::Decision::TradeSlotsOccupied},
        {&tc::Evidence::cursorEmpty, false, tc::Decision::CursorOccupied},
        {&tc::Evidence::transactionsSettled, false, tc::Decision::TransactionsPending},
    };
    for (const auto& change : changedFacts) {
        e = eligible();
        e.*(change.field) = change.value;
        assert(!pending.request(e));
        assert(pending.request(eligible()));
        assert(pending.consume(e) == change.decision);
        assert(!pending.pending());
    }
    e = eligible();
    assert(pending.request(e));
    assert(!pending.request(e)); // Do not overwrite an outstanding request.
    e.merchantId = 100;
    assert(pending.consume(e) == tc::Decision::SessionChanged);
    assert(!pending.pending());
    assert(pending.consume(eligible()) == tc::Decision::NoTradeSession);

    e = eligible();
    assert(pending.request(e));
    e.worldEpoch = 8; // Container and merchant IDs can be reused in another world.
    assert(pending.consume(e) == tc::Decision::SessionChanged);
    e = eligible();
    assert(pending.request(e));
    e.singlePlayerSession = false; // Hosting state may change while queued.
    assert(pending.consume(e) == tc::Decision::NotSinglePlayer);
    e = eligible();
    assert(pending.request(e));
    e.sessionId = 43;
    assert(pending.consume(e) == tc::Decision::SessionChanged);
    e = eligible();
    assert(pending.request(e));
    e.hasTraded = true; // A trade between the click and server tick blocks cycling.
    assert(pending.consume(e) == tc::Decision::AlreadyTraded);
    e = eligible();
    assert(pending.request(e));
    e.tradeSlotsEmpty = false;
    assert(pending.consume(e) == tc::Decision::TradeSlotsOccupied);
    e = eligible();
    assert(pending.request(e));
    e.cursorEmpty = false; // Cursor changes between click and world processing.
    assert(pending.consume(e) == tc::Decision::CursorOccupied);
    e = eligible();
    assert(pending.request(e));
    e.transactionsSettled = false; // A client inventory request is now in flight.
    assert(pending.consume(e) == tc::Decision::TransactionsPending);
    e = eligible();
    assert(pending.request(e));
    e.transactionsSettled.reset(); // Unknown never means settled.
    assert(pending.consume(e) == tc::Decision::UnknownState);
    e = eligible();
    assert(pending.request(e));
    assert(pending.consume(e) == tc::Decision::Allow);
    assert(!pending.pending());
    assert(pending.request(e));
    pending.cancel();
    assert(!pending.pending());
    assert(pending.consume(e) == tc::Decision::NoTradeSession);

    // Concurrent callers may submit or consume only one outstanding request.
    // This exercises the mailbox, not Minecraft's thread or lifetime semantics.
    std::atomic<int> accepted{0};
    std::vector<std::thread> threads;
    for (int i = 0; i < 16; ++i) {
        threads.emplace_back([&] { if (pending.request(eligible())) ++accepted; });
    }
    for (auto& thread : threads) thread.join();
    assert(accepted == 1);
    threads.clear();
    std::atomic<int> consumed{0};
    for (int i = 0; i < 16; ++i) {
        threads.emplace_back([&] { if (pending.consume(eligible()) == tc::Decision::Allow) ++consumed; });
    }
    for (auto& thread : threads) thread.join();
    assert(consumed == 1 && !pending.pending());

    std::cout << "Trade Cycling safety policy tests passed\n";
}
