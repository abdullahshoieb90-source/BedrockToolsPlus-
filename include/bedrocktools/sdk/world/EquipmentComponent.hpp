#pragma once

// entt resolves components by their (pretty-function derived) type name, so
// this must be spelled exactly like the game's component and live at global
// scope; wrapping it in a namespace would silently make tryGetComponent fail.
struct ActorEquipmentComponent {
    void* hand;
    void* armorContainer;
};
static_assert(sizeof(ActorEquipmentComponent) == 0x10);
