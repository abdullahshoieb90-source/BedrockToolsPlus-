#pragma once

#include <bedrocktools/events/Event.hpp>

namespace bedrocktools::events {

// Published around ActorRenderDispatcher::render by the Sodium render bridge.
// The local player is never culled, so every Before event for it is followed
// by an After event on the same render thread. Modules can use this to apply a
// visual-only transform and restore it without installing a second inline hook
// on the same game function.
enum class ActorRenderPhase : std::uint8_t {
    Before,
    After,
};

struct ActorRenderEvent {
    static constexpr EventType type = EventType::ActorRender;
    ActorRenderPhase phase;
    void* renderContext;
    void* actor;
};

} // namespace bedrocktools::events
