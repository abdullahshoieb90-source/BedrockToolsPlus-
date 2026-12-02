#include "autofishing.hpp"

AutoFishingModule::AutoFishingModule(autofishing::Platform* platform)
    : Module("AutoFishing", "Automatically reel and recast a verified fishing rod"),
      mPlatform(platform) {}

void AutoFishingModule::onEnable() {
    std::lock_guard lock(mMutex);
    mSession.stop();
    mEventCount = 0;
    mActive = true;
    mAwaitingManualCast = true;
}

void AutoFishingModule::onDisable() {
    std::lock_guard lock(mMutex);
    mActive = false;
    stopLocked();
}

void AutoFishingModule::stopLocked() noexcept {
    mAwaitingManualCast = false;
    mEventCount = 0;
    mSession.stop();
}

bool AutoFishingModule::readFrame(void* player, autofishing::Frame& frame) noexcept {
    if (!mActive || !player || !mPlatform || !mPlatform->observe(player, frame)) return false;
    // The module lifecycle, not the adapter, determines whether it is enabled.
    // Unknown screen/item/durability evidence never authorizes an action.
    frame.observation.enabled = mActive;
    frame.observation.inGameplay = frame.observation.inGameplay &&
                                   frame.screen == autofishing::ScreenState::Gameplay;
    frame.observation.rodVerified = frame.observation.rodVerified && frame.rod.usable();
    return true;
}

void AutoFishingModule::onPlayerTick(void* localPlayer) noexcept {
    using namespace autofishing;
    std::lock_guard lock(mMutex);
    if (!mActive) { stopLocked(); return; }
    Frame frame{};
    if (!readFrame(localPlayer, frame)) { stopLocked(); return; }

    if (mAwaitingManualCast) {
        // Wait for a positively identified bobber from the initial manual cast.
        // Never auto-rearm after a timeout, queue overflow or an input failure.
        if (!mSession.arm(frame.session, frame.observation)) return;
        mAwaitingManualCast = false;
    }
    for (std::size_t i = 0; i < mEventCount; ++i)
        mSession.onBite(frame.session, frame.observation, mEvents[i]);
    mEventCount = 0;
    const Action action = mSession.tick(frame.session, frame.observation);
    if (action != Action::None && !mPlatform->useRod(localPlayer, action, frame)) stopLocked();
}

void AutoFishingModule::postBite(const autofishing::BiteEvent& event) noexcept {
    std::lock_guard lock(mMutex);
    if (!mActive || mAwaitingManualCast || mSession.phase() == autofishing::Phase::Off) return;
    // Fail closed on overflow rather than dropping an event and later acting on
    // a partial queue whose ordering or freshness can no longer be trusted.
    if (mEventCount == mEvents.size()) { stopLocked(); return; }
    mEvents[mEventCount++] = event;
}

autofishing::Phase AutoFishingModule::phase() const noexcept {
    std::lock_guard lock(mMutex);
    return mSession.phase();
}

std::uint64_t AutoFishingModule::epoch() const noexcept {
    std::lock_guard lock(mMutex);
    return mSession.epoch();
}
