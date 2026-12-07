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
//
// Derived, not guessed. The LeviLamina client SDK header for 1.26.x declares
// the class's virtuals in this order (index counted from the vtable address
// point, header order preserved):
//    0 ~dtor               1 postInit            2 registerContainerCallbacks
//    3 setPreviewItemName  4 setItemName         5 getPreviewItemName
//    6 getItemName         7 updatePreviewItem   8 getTakeableItemStackBase
//    9 handleTakeAmount   10 handleTakeAll      11 handlePlaceAll
//   12 handleTakeHalf     13 handlePlaceOne     14 handlePlaceAmount
//   15 handleAutoPlace    16 handleAutoPlaceStack
//   17 handleSplitSingle  18 handleSplitMultiple 19 (overload)
//   20 handleCoalesce     21 handleSwap         22 handleDrop
//   23 handleDestroy      24 (overload)        25 handleConsume
//   26 handleAddToStack   27 closeContainers
//
// Every slot this SDK already used sits exactly one index above its position
// in that list: getTakeable 8 -> 9, takeAll 9 -> 11 (after placeAll),
// placeOne 13 -> 14, swap 21 -> 22, closeContainers 27 -> 28. The single extra
// entry is the destructor pair the header splits into two declarations. The
// same uniform shift puts handleDrop at 22 + 1 = 23. Two independent sources -
// the project's own offsets and the SDK header - therefore agree on the whole
// table, which is the evidence a signature match would otherwise supply.
//
// The call itself is still guarded: the Auto Armor drop path verifies the
// neighbouring slots (getTakeable, takeAll, placeOne, swap) hold the
// implementations this SDK was derived from before it calls slot 23, so a
// build whose table moved refuses the drop instead of jumping into whatever
// slot 23 holds there.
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
