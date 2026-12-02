#pragma once

#include <cstdint>
#include <mutex>
#include <optional>

// Pure safety policy for the future single-player Trade Cycling adapter.
// This does not access game memory or change offers. All evidence must be
// obtained and checked again on the authoritative world thread before use.
namespace bedrocktools::tradecycling {

enum class Decision {
    Allow,
    UnknownState,
    UnsupportedBuild,
    NotLocalWorld,
    NotSinglePlayer,
    NoTradeSession,
    NotVillager,
    VillagerUnavailable,
    AlreadyTraded,
    ProfessionLocked,
    NoWorkstation,
    TradeSlotsOccupied,
    CursorOccupied,
    TransactionsPending,
    SessionChanged,
};

struct Evidence {
    // A version string or externally supplied library alone is not proof of the
    // exact loaded build. Verification must apply to the current process.
    std::optional<bool> buildVerified;
    std::optional<bool> localWorld;
    // Local hosting is not by itself proof that this is a single-player session.
    std::optional<bool> singlePlayerSession;
    std::optional<bool> tradeSessionOpen;
    std::optional<bool> isVillager;
    std::optional<bool> villagerAvailable;
    std::optional<bool> hasTraded;
    // Profession lock is a separate restriction, not evidence of never trading.
    // A missing native component, unsupported build, or uncertain result is unknown.
    std::optional<bool> professionUnlocked;
    std::optional<bool> hasWorkstation;
    // All trade inputs and output, not just one slot.
    std::optional<bool> tradeSlotsEmpty;
    // Cursor/held item and both sides' in-flight inventory operations need
    // separate evidence; empty server slots alone are not sufficient.
    std::optional<bool> cursorEmpty;
    std::optional<bool> transactionsSettled;
    // Epochs must change on world replacement and every trade-session open;
    // a reusable container ID or client-side pointer is not enough.
    std::optional<std::uint64_t> worldEpoch;
    std::optional<std::uint64_t> sessionId;
    // Merchant identity must be sourced from the authoritative game state.
    std::optional<std::uint64_t> merchantId;
};

struct Target {
    std::uint64_t worldEpoch;
    std::uint64_t sessionId;
    std::uint64_t merchantId;
};

inline Decision evaluate(const Evidence& e, const std::optional<Target>& expected = std::nullopt) noexcept {
    if (!e.buildVerified || !e.localWorld || !e.singlePlayerSession || !e.tradeSessionOpen || !e.isVillager || !e.villagerAvailable ||
        !e.hasTraded || !e.professionUnlocked || !e.hasWorkstation || !e.tradeSlotsEmpty || !e.cursorEmpty || !e.transactionsSettled ||
        !e.worldEpoch || !e.sessionId || !e.merchantId) {
        return Decision::UnknownState;
    }
    if (!*e.buildVerified) return Decision::UnsupportedBuild;
    if (!*e.localWorld) return Decision::NotLocalWorld;
    if (!*e.singlePlayerSession) return Decision::NotSinglePlayer;
    if (!*e.tradeSessionOpen) return Decision::NoTradeSession;
    if (!*e.isVillager) return Decision::NotVillager;
    if (!*e.villagerAvailable) return Decision::VillagerUnavailable;
    if (*e.hasTraded) return Decision::AlreadyTraded;
    if (!*e.professionUnlocked) return Decision::ProfessionLocked;
    if (!*e.hasWorkstation) return Decision::NoWorkstation;
    if (!*e.tradeSlotsEmpty) return Decision::TradeSlotsOccupied;
    if (!*e.cursorEmpty) return Decision::CursorOccupied;
    if (!*e.transactionsSettled) return Decision::TransactionsPending;
    if (expected && (expected->worldEpoch != *e.worldEpoch || expected->sessionId != *e.sessionId ||
                     expected->merchantId != *e.merchantId)) {
        return Decision::SessionChanged;
    }
    return Decision::Allow;
}

// A UI action captures only stable IDs. A second press cannot overwrite a
// pending request. The mutex protects the mailbox, NOT the game state: the
// eventual adapter must collect evidence and apply changes on the authoritative
// world thread as one serialized operation. cancel() cannot revoke an already
// consumed request; lifecycle and session invalidation still require world-side
// revalidation immediately before any mutation.
class PendingRequest {
public:
    bool request(const Evidence& e) {
        std::lock_guard lock(mutex_);
        if (target_ || evaluate(e) != Decision::Allow) return false;
        target_ = Target{*e.worldEpoch, *e.sessionId, *e.merchantId};
        return true;
    }

    Decision consume(const Evidence& authoritative) {
        std::lock_guard lock(mutex_);
        if (!target_) return Decision::NoTradeSession;
        const Target target = *target_;
        target_.reset();
        return evaluate(authoritative, target);
    }

    void cancel() { std::lock_guard lock(mutex_); target_.reset(); }
    bool pending() const { std::lock_guard lock(mutex_); return target_.has_value(); }

private:
    mutable std::mutex mutex_;
    std::optional<Target> target_;
};

} // namespace bedrocktools::tradecycling
