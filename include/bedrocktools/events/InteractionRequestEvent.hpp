#pragma once

#include <bedrocktools/events/Event.hpp>
#include <bedrocktools/events/GameModeActionEvent.hpp>
#include <cstdint>

namespace bedrocktools::events {

// Which player-initiated interaction a click is about to produce.
//
// GameModeActionEvent reports an interaction AFTER the game ran it, so it can
// only be observed. InteractionRequestEvent is published BEFORE, on the same
// detours, and is cancellable: a subscriber that cancels it stops the click
// from ever reaching the game (no damage, no packet, no block placed or
// broken). Click Limiter is the only in-tree subscriber; the event is part of
// the public SDK so other native mods can veto interactions too.
//
// The two events are deliberately independent. Cancelling a request suppresses
// the matching GameModeActionEvent as well, because the original function is
// never called - so observers never see an interaction that did not happen.
enum class InteractionRequest : std::uint8_t {
    UseItem,
    UseItemAsAttack,
    UseItemOn,
    Interact,
    StartDestroyBlock,
    StartBuildBlock,
    // The per-tick repeat the game drives while a destroy target is held down.
    // Only published when the build's vtable slot for it was actually read;
    // see SignatureId::GameModeContinueDestroyBlock.
    ContinueDestroyBlock
};

struct InteractionRequestEvent : Cancellable {
    static constexpr EventType type = EventType::InteractionRequest;

    InteractionRequestEvent(GameModeType modeType, InteractionRequest requestKind, void* mode,
                            const void* position = nullptr)
        : modeKind(modeType), kind(requestKind), gameMode(mode), blockPosition(position) {}

    GameModeType modeKind;
    InteractionRequest kind;
    void* gameMode;
    // Valid only during publication, and only for the block-shaped requests.
    // Subscribers must copy what they need, never retain the pointer - the
    // same rule GameModeActionEvent::blockPosition states.
    const void* blockPosition;
};

}
