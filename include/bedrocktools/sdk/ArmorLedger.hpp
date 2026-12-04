#pragma once

// A small record of the armor that changed hands during one container visit,
// shared by Chest Stealer (which takes armor out of a container) and Auto
// Armor (which can hand the useless pieces back).
//
// Why this exists at all: without it the two modules fight each other. Chest
// Stealer takes a weak helmet, Auto Armor hands it back, Chest Stealer takes
// it again - forever, on any configuration that does not already stop Chest
// Stealer from re-taking a piece. The ledger breaks that loop: a piece Auto
// Armor gave back is refused by Chest Stealer for the rest of the session.
//
// It also answers the question the "only what arrived this session" disposal
// scope asks: was this piece in the player's inventory already, or did it just
// come out of the container?
//
// Nothing here reads game memory or calls a game function. A piece is named by
// what both modules can already read through resolved signatures: its raw name
// id and its damage value. Either module may be absent from a build - a
// standalone pack contains only one of them - in which case one side simply
// never calls in and the other sees an empty ledger.

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace bedrocktools::sdk::armorledger {

// What identifies one armor piece well enough for the two modules to agree on
// it. Both sides build this from ItemStackBase::getRawNameId and
// ItemStackBase::getDamageValue, so neither has to share a classification.
struct Fingerprint {
    std::string rawNameId;
    int damage = 0;

    bool operator==(const Fingerprint& other) const noexcept {
        return damage == other.damage && rawNameId == other.rawNameId;
    }
};

// How many distinct pieces one session remembers. A container visit that moves
// more armor than this is not a case worth growing memory for; the ledger
// stops recording and the disposal rule falls back to keeping the item,
// because an unknown piece is never in scope.
inline constexpr std::size_t kMaxTrackedPieces = 64;

// Armor that entered the player's inventory during this session: taken out of
// a container by Chest Stealer, or taken off by Auto Armor when it equipped
// something better. Both are "this just showed up", which is exactly the scope
// the Clean Up rule is allowed to act on.
void recordArrived(std::string_view rawNameId, int damage);

// Armor Auto Armor handed back to a container. Chest Stealer refuses to take
// these again for the rest of the session, which is what stops the two modules
// from passing the same piece back and forth.
void recordDisposed(std::string_view rawNameId, int damage);

// Did this piece enter the inventory during this session?
bool arrivedThisSession(std::string_view rawNameId, int damage);

// Was this piece handed back during this session?
bool wasDisposed(std::string_view rawNameId, int damage);

// Called when a container session starts or ends. The ledger only ever
// describes the visit in progress.
void clearSession();

// Diagnostics: how many pieces each side recorded, and whether the session ran
// past kMaxTrackedPieces.
struct Counts {
    std::size_t arrived = 0;
    std::size_t disposed = 0;
    bool overflowed = false;
};
Counts counts();

} // namespace bedrocktools::sdk::armorledger
