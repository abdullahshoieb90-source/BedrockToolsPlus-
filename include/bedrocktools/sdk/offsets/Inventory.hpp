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
// Verified from ContainerManagerController::_transfer (0x1012D4AC: add x0, x22, #0x28),
// unordered_map::find (0x9107ED4), and closeContainers (0x10135B94: ldr x8, [x0, #0x40]):
// libc++ std::unordered_map<std::string, std::shared_ptr<ContainerController>>.
inline constexpr std::size_t ContainerManagerControllerContainersMap = 0x28;
inline constexpr std::size_t ContainerManagerControllerContainersFirstNode = 0x38;
inline constexpr std::size_t ContainerManagerControllerContainersSize = 0x40;
inline constexpr std::size_t ContainerMapNodeNext = 0x0;
inline constexpr std::size_t ContainerMapNodeKey = 0x10;
inline constexpr std::size_t ContainerMapNodeControllerPtr = 0x28;
// Verified from ContainerManagerController::handleSwap (0x101323DC: ldr x8, [x0, #0x88]):
// std::unique_ptr<ContainerScreenSimulation> mSimulation (nullptr on 1.26.60.X client).
inline constexpr std::size_t ContainerManagerControllerSimulation = 0x88;
// Verified from ContainerManagerController::getTakeableItemStackBase (0x1012C714: ldr w19, [x1, #0x18]).
inline constexpr std::size_t SlotDataCollectionIndex = 0x18;

}
