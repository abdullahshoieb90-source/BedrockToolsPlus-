#pragma once

#include <cstddef>

namespace bedrocktools::sdk::offsets {

namespace VTable {
inline constexpr std::size_t ClientInstance_getRegion = 30;
inline constexpr std::size_t BlockSource_getDimensionId = 19;
inline constexpr std::size_t Dimension_getDimensionId = 4;
inline constexpr std::size_t Level_getOrCreateDimension = 6;
inline constexpr std::size_t Level_getDimension = 7;
inline constexpr std::size_t RenderMaterialGroup_getMaterial = 2;
inline constexpr std::size_t HoverTextRendererRenderHoverBox = 17;
inline constexpr std::size_t MinecraftUIRenderContextGetLineLength = 2;
inline constexpr std::size_t MinecraftUIRenderContextDrawText = 6;
inline constexpr std::size_t MinecraftUIRenderContextDrawTextView = 7;
inline constexpr std::size_t MinecraftUIRenderContextFlushText = 8;
inline constexpr std::size_t MinecraftUIRenderContextDrawImage = 9;
inline constexpr std::size_t MinecraftUIRenderContextDrawNineslice = 10;
inline constexpr std::size_t MinecraftUIRenderContextFlushImages = 11;
inline constexpr std::size_t MinecraftUIRenderContextFillRectangle = 17;
inline constexpr std::size_t MinecraftUIRenderContextGetFullClippingRectangle = 28;
inline constexpr std::size_t MinecraftUIRenderContextFinish = 31;
inline constexpr std::size_t MinecraftUIRenderContextRemovePersistentMeshes = 32;
inline constexpr std::size_t MinecraftUIRenderContextGetTexture = 33;
inline constexpr std::size_t HudCameraRendererRender = 17;
inline constexpr std::size_t HudMobEffectsRendererRender = 17;
inline constexpr std::size_t HudPlayerRendererRender = 17;
inline constexpr std::size_t InventoryItemRendererRender = 17;
inline constexpr std::size_t HotBarSlotsRendererRender = 17;
inline constexpr std::size_t ClientInstanceGetMinecraftGame = 79;
inline constexpr std::size_t ClientInstanceGetLocalPlayer = 31;
inline constexpr std::size_t ActorDtor = 8;
inline constexpr std::size_t ActorNormalTick = 25;
inline constexpr std::size_t PlayerGetCarriedItem = 78;
inline constexpr std::size_t GameModeUseItem = 12;
inline constexpr std::size_t ContainerScreenControllerTick = 3;
inline constexpr std::size_t ContainerScreenControllerOnLeave = 16;
inline constexpr std::size_t ContainerScreenControllerHandleSelectSlot = 58;
inline constexpr std::size_t ContainerScreenControllerGetSelectedSlotInfo = 59;
inline constexpr std::size_t ContainerManagerControllerGetTakeableItemStackBase = 9;
inline constexpr std::size_t ContainerManagerControllerHandleTakeAll = 11;
inline constexpr std::size_t ContainerManagerControllerHandlePlaceOne = 14;
inline constexpr std::size_t ContainerManagerControllerHandleSwap = 22;
// ContainerManagerController::handleDrop(SlotData const&, ItemTransferAmount).
// Verified in the 1.26.60.x AArch64 library: slot 23 is the small wrapper at
// 0x101327CC which sets the operation selector to Drop and tail-calls the shared
// remove implementation at 0x101327D8. The sibling wrappers at slots 24/25/26
// do the same for Destroy/Consume, and the shared body constructs
// ItemStackRequestActionDrop at 0x10132BA8 before flushing the request scope.
//
// ItemTransferAmount is a 12-byte value passed in x2/x3 on AArch64:
//   +0x00 int32 tag       (RequestAmount=0, TakeType=1, PlaceType=2)
//   +0x04 int32 value     (requested count for RequestAmount)
//   +0x08 uint8 hasLimit
// The constructors at 0x10185B90/0x10185B9C/0x10185BAC write those exact
// offsets, and the shared body reads the tag from the low word and the value
// from the high word. It is therefore a register-passed value here, not an
// invisible-reference pointer.
inline constexpr std::size_t ContainerManagerControllerHandleDrop = 23;
inline constexpr std::size_t ContainerManagerControllerCloseContainers = 28;
inline constexpr std::size_t PlayerGetItemUseDuration = 148;
inline constexpr std::size_t ItemGetMaxUseDuration = 6;
inline constexpr std::size_t ItemGetMaxDamage = 37;
inline constexpr std::size_t ItemUse = 82;
inline constexpr std::size_t ItemGetAnimationFrameFor = 120;
inline constexpr std::size_t ClientInstanceGetGuiScale = 210;
}

namespace ClientInstance {
inline constexpr std::size_t mGuiData = 0x648;
inline constexpr std::size_t mLevelRenderer = 0x1B8;
}

}
