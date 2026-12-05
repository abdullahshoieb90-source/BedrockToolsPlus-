#pragma once

#include <cstdint>

namespace bedrocktools::events {

enum class EventType : std::uint32_t {
    Frame = 1,
    LocalPlayerTick,
    ClientInstanceUpdate,
    Attack,
    MouseInput,
    ScreenState,
    LocalPlayerPreTick,
    GameModeAction,
    ContainerSlotSelected,
    // Published before the game runs a player interaction, and cancellable.
    // Appended rather than inserted: these values are the public SDK's
    // subscription keys, so a third-party mod built against an older header
    // must keep meaning the same event.
    InteractionRequest
};

enum class EventPriority : std::int32_t {
    First = 200,
    Early = 100,
    Normal = 0,
    Late = -100,
    Last = -200
};

class Cancellable {
public:
    bool cancelled() const { return mCancelled; }
    void cancel(bool value = true) { mCancelled = value; }

private:
    bool mCancelled = false;
};

}
