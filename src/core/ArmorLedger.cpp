#include <bedrocktools/sdk/ArmorLedger.hpp>

#include <algorithm>
#include <mutex>
#include <vector>

namespace bedrocktools::sdk::armorledger {
namespace {

// Chest Stealer runs on the game update thread and Auto Armor also runs from a
// container tick hook, so both sides can touch this from different threads.
// The lists are tiny and touched a few times per container visit, so one mutex
// is cheaper than anything clever.
std::mutex g_mutex;
std::vector<Fingerprint> g_arrived;
std::vector<Fingerprint> g_disposed;
bool g_overflowed = false;

bool contains(const std::vector<Fingerprint>& list, std::string_view rawNameId, int damage) {
    return std::any_of(list.begin(), list.end(), [&](const Fingerprint& entry) {
        return entry.damage == damage && entry.rawNameId == rawNameId;
    });
}

// Records a piece once. A second copy of the same piece adds nothing: the
// questions asked of this ledger are "was it seen" questions, not counts.
void record(std::vector<Fingerprint>& list, std::string_view rawNameId, int damage) {
    if (rawNameId.empty()) return;
    if (contains(list, rawNameId, damage)) return;
    if (list.size() >= kMaxTrackedPieces) {
        g_overflowed = true;
        return;
    }
    list.push_back(Fingerprint{std::string(rawNameId), damage});
}

} // namespace

void recordArrived(std::string_view rawNameId, int damage) {
    const std::lock_guard lock(g_mutex);
    record(g_arrived, rawNameId, damage);
}

void recordDisposed(std::string_view rawNameId, int damage) {
    const std::lock_guard lock(g_mutex);
    record(g_disposed, rawNameId, damage);
}

bool arrivedThisSession(std::string_view rawNameId, int damage) {
    const std::lock_guard lock(g_mutex);
    return contains(g_arrived, rawNameId, damage);
}

bool wasDisposed(std::string_view rawNameId, int damage) {
    const std::lock_guard lock(g_mutex);
    return contains(g_disposed, rawNameId, damage);
}

void clearSession() {
    const std::lock_guard lock(g_mutex);
    g_arrived.clear();
    g_disposed.clear();
    g_overflowed = false;
}

Counts counts() {
    const std::lock_guard lock(g_mutex);
    return Counts{g_arrived.size(), g_disposed.size(), g_overflowed};
}

} // namespace bedrocktools::sdk::armorledger
