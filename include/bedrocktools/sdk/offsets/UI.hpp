#pragma once

#include <cstddef>

namespace bedrocktools::sdk::offsets {

namespace ControlOptionEditorControl {
inline constexpr std::size_t mReservedAreas = 0x120;
inline constexpr std::size_t ReservedAreaEntrySize = 0x30;
}

namespace GuiData {
inline constexpr std::size_t mGuiMessages = 0x168;
inline constexpr std::size_t mGuiMessagesEnd = 0x170;
}

namespace GuiMessage {
inline constexpr std::size_t Size = 0xE0;
inline constexpr std::size_t Type = 0x0;
inline constexpr std::size_t Message = 0x8;
inline constexpr std::size_t FullString = 0x70;
inline constexpr std::size_t FilteredFullString = 0x88;
inline constexpr std::size_t FilteredFullStringPresent = 0xA0;
}

namespace MapPreview {
inline constexpr std::size_t ItemStackBaseUserData = 0x10;
inline constexpr std::size_t CompoundTagTreeRoot = 0x8;
inline constexpr std::size_t CompoundTagTreeEnd = 0x10;
inline constexpr std::size_t NbtNodeNumericValue = 0x40;
inline constexpr std::size_t NbtNodeType = 0x60;
inline constexpr std::size_t HoverRendererCursorX = 0x40;
inline constexpr std::size_t HoverRendererCursorY = 0x44;
inline constexpr std::size_t MapItemSavedDataPixels = 0x30;
inline constexpr std::size_t MinecraftUIRenderContextScreenContext = 0x10;
inline constexpr std::size_t RenderMeshDataSize = 0x58;
}

namespace MinecraftUIRenderContext {
inline constexpr std::size_t mClient = 0x8;
}

namespace HudPlayerRenderer {
// Float countdown checked at the start of HudPlayerRenderer::render (slot 17):
// when <= 0.0f the vanilla renderer skips drawing the HUD paper doll.
inline constexpr std::size_t mTimeRemaining = 0xC;
}

namespace UIControl {
// Verified from HudPlayerRenderer::render and InventoryItemRenderer::render:
//   UIControl::getPosition    (0x9A60F70: add x0, x19, #0x10)
//   UIControl::getSize        (0x9A60F68: add x0, x0, #0x40)
//   UIControl::getPropertyBag (0x9A5FF48: ldr x0, [x0, #0x70])
inline constexpr std::size_t mPosition = 0x10;
inline constexpr std::size_t mSize = 0x40;
inline constexpr std::size_t mPropertyBag = 0x70;
inline constexpr std::size_t PropertyBagJsonOffset = 0x8;
}

namespace InventoryItemRenderer {
// Verified from InventoryItemRenderer::render (0x9A26804) and _render (0x9A25EE8):
//   0x9A26840: ldrb w8, [x0, #0x69]  (hidden/disabled flag)
//   0x9A26830: ldr  x8, [x0, #0xf0]  (SharedCounter<Item>*)
//   0x9A25FA8: add  x0, x20, #0xf8   (ItemStackBase)
inline constexpr std::size_t mHidden = 0x69;
inline constexpr std::size_t mItemCounter = 0xF0;
inline constexpr std::size_t mItemStack = 0xF8;
}

namespace ShulkerPreview {
inline constexpr std::size_t ItemStackBaseItem = 0x8;
inline constexpr std::size_t ItemStackBaseUserData = 0x10;
inline constexpr std::size_t SharedCounterPointer = 0x0;
inline constexpr std::size_t ItemId = 0x8A;
inline constexpr std::size_t CompoundTagTreeRoot = 0x8;
inline constexpr std::size_t CompoundTagTreeEnd = 0x10;
inline constexpr std::size_t NbtNodePayload = 0x38;
inline constexpr std::size_t NbtNodeNumericValue = 0x40;
inline constexpr std::size_t NbtNodeType = 0x60;
inline constexpr std::size_t HoverRendererCursorX = 0x40;
inline constexpr std::size_t HoverRendererCursorY = 0x44;
inline constexpr std::size_t MinecraftUIRenderContextClient = 0x8;
inline constexpr std::size_t MinecraftUIRenderContextScreenContext = 0x10;
inline constexpr std::size_t ClientInstanceMinecraftGame = 0x1B0;
inline constexpr std::size_t BaseActorRenderContextItemRenderer = 0x58;
inline constexpr std::size_t BaseActorRenderContextStorageSize = 0x400;
inline constexpr std::size_t ItemStackStorageSize = 0x800;
}

}
