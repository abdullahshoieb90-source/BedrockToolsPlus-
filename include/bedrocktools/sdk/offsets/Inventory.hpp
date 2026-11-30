#pragma once

#include <cstddef>

namespace bedrocktools::sdk::offsets::Inventory {

inline constexpr std::size_t PlayerInventory = 0x590;
// Verified from Player::getCarriedItem (0x10202DE0: ldr w1, [x8, #0x10]).
inline constexpr std::size_t PlayerInventorySelectedSlot = 0x10;
inline constexpr std::size_t PlayerInventoryContainer = 0xB8;
inline constexpr std::size_t ItemStackItemCounter = 0x8;
inline constexpr std::size_t ItemStackCount = 0x22;
inline constexpr std::size_t ItemStackValid = 0x23;
inline constexpr std::size_t ItemGetDescriptionIdVtableIndex = 5;
inline constexpr std::size_t FillingContainerItems = 0x140;
inline constexpr std::size_t ItemStackSize = 0x98;

// Verified from ContainerScreenController::onLeave (0x9DD1158: ldr x0, [x0, #0xe80])
// and ContainerScreenController::tick (0x9DD04B4: ldr x0, [x19, #0xe80]) on 1.26.60.X.
inline constexpr std::size_t ContainerScreenControllerManager = 0xE80;
// Verified from ContainerManagerController::handleSwap (0x101323DC: ldr x8, [x0, #0x88]).
inline constexpr std::size_t ContainerManagerControllerNetManager = 0x88;
// Verified from ContainerManagerController::getTakeableItemStackBase (0x1012C714: ldr w19, [x1, #0x18]).
inline constexpr std::size_t SlotDataCollectionIndex = 0x18;

}
