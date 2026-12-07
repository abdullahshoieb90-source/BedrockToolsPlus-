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
// ContainerManagerController::handleDrop(SlotData const& srcSlot,
//                                        ItemTransferAmount transferAmount).
//
// Derived, then VERIFIED. The LeviLamina header for 1.26.x, which is generated
// from the shipped library itself, lists the virtuals in this order (header
// index, destructor pair first):
//    0 ~dtor (S)  1 ~dtor (C)  2 postInit           3 registerContainerCallbacks
//    4 setPreviewItemName        5 setItemName       6 getPreviewItemName
//    7 getItemName               8 updatePreviewItem 9 getTakeableItemStackBase
//   10 handleTakeAmount         11 handleTakeAll    12 handlePlaceAll
//   13 handleTakeHalf           14 handlePlaceOne   15 handlePlaceAmount
//   16 handleAutoPlace          17 handleAutoPlaceStack
//   18 handleSplitSingle        19 handleSplitMultiple  20 handleSplitMultiple (2)
//   21 handleCoalesce           22 handleSwap       23 handleDrop
//   24 handleDestroy (SelectedSlotInfo)  25 handleDestroy (SlotData)
//   26 handleConsume            27 handleAddToStack 28 closeContainers
// (29 isOutputSlot, 30 _updateItemStackRequest and the protected _on* hooks
// follow; the module never touches them.)
//
// The four anchors the module resolves by RTTI land exactly on 9, 11, 14 and 22
// in a real table, and closeContainers on 28, so the project's slots are this
// header index with the destructor pair already counted as slots 0 and 1 --
// i.e. the same numbers, not +1.
//
// The payload is passed BY VALUE: the header has no `&` on the second
// parameter, and the mangled name confirms it (`...ERK8SlotData18ItemTransferAmount`,
// where a reference would be `...RK18ItemTransferAmount`).
// scripts/verify_handle_drop.py checks the table, the anchor symbols and the
// payload form against a concrete libminecraftpe.so.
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
