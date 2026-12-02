#pragma once

#include "../Module.hpp"
#include "autofishing_session.hpp"

#include <array>
#include <cstddef>
#include <mutex>

// This module is intentionally not registered or packaged yet. The game-facing
// adapter below has no Android implementation until input, ownership, event and
// lifetime semantics have been verified for the build.
namespace autofishing {

enum class ScreenState { Unknown, Gameplay, Other };
enum class HeldItem { Unknown, FishingRod, Other };

// Values are supplied by a future verified adapter; unknown fields fail closed.
// A safety reserve avoids using a rod close to breaking. This is a conservative
// policy, not proof that the platform read the correct item or durability.
struct RodEvidence {
    HeldItem item = HeldItem::Unknown;
    bool selectedMainHand = false;
    bool durabilityKnown = false;
    int damage = 0;
    int maxDurability = 0;

    bool usable() const noexcept {
        constexpr int reserve = 8;
        return item == HeldItem::FishingRod && selectedMainHand && durabilityKnown &&
               maxDurability > 0 && damage >= 0 && damage < maxDurability &&
               maxDurability - damage > reserve;
    }
};

struct Frame {
    SessionKey session{};
    Observation observation{};
    ScreenState screen = ScreenState::Unknown;
    RodEvidence rod{};
};

class Platform {
public:
    virtual ~Platform() = default;

    // Use the current LocalPlayer only during this call on the tick thread.
    // Return no retained game pointers in Frame; return false on uncertainty.
    // The implementation must not call back into AutoFishingModule.
    virtual bool observe(void* localPlayer, Frame& frame) noexcept = 0;

    // Revalidate identity, gameplay context, selected rod and action
    // preconditions immediately before sending native input. The player pointer
    // is valid only for this call. True means accepted, not server-confirmed.
    // The implementation must not call back into AutoFishingModule.
    virtual bool useRod(void* localPlayer, Action action, const Frame& frame) noexcept = 0;
};

} // namespace autofishing

class AutoFishingModule : public Module {
public:
    // The non-owning platform must outlive this module. A null platform fails
    // closed and cannot install hooks or send input.
    explicit AutoFishingModule(autofishing::Platform* platform = nullptr);
    void onEnable() override;
    void onDisable() override;

    // Called by the existing LocalPlayerTick event on the game thread.
    void onPlayerTick(void* localPlayer) noexcept;

    // May be called by a verified event source on another thread. The source
    // must capture session, epoch and timestamp at event observation time.
    // No game pointer may be retained in the event.
    void postBite(const autofishing::BiteEvent& event) noexcept;
    autofishing::Phase phase() const noexcept;
    std::uint64_t epoch() const noexcept;

private:
    bool readFrame(void* localPlayer, autofishing::Frame& frame) noexcept;
    void stopLocked() noexcept;

    autofishing::Platform* mPlatform;
    mutable std::mutex mMutex;
    autofishing::Session mSession{};
    std::array<autofishing::BiteEvent, 64> mEvents{};
    std::size_t mEventCount = 0;
    bool mActive = false;
    bool mAwaitingManualCast = false;
};
