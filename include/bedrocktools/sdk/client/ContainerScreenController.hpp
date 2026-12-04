#pragma once

// Thin, version-tolerant adapter over the game's native
// ContainerScreenController, used by ChestStealer.
//
// The historical ChestStealer (PR #252/#253) referenced this header but it was
// never present in the tree. The adapter only calls native entry points that
// are resolved at runtime through the existing signature table, and validates
// the controller-owned manager before using the version-specific manager
// layout. Unknown containers are never probed without an upper bound.
//
// This is an ABI adapter, not evidence that a move was accepted by a server.
// The final authority for a transfer remains the game's own auto-place path.

#include <bedrocktools/memory/Signatures.hpp>

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace bedrocktools::sdk {

class ItemStack {
public:
    ItemStack() = default;
    explicit ItemStack(const void* nativeStack) : m_stack(nativeStack) {}

    [[nodiscard]] bool valid() const { return m_stack != nullptr; }
    [[nodiscard]] const void* native() const { return m_stack; }

    [[nodiscard]] bool empty() const;
    [[nodiscard]] int count() const;
    [[nodiscard]] std::string rawNameId() const;
    [[nodiscard]] int maxDamage() const;
    [[nodiscard]] int damage() const;
    [[nodiscard]] bool isBlock() const;

private:
    const void* m_stack = nullptr;
};

// A slot bound for the requested collection.
//
// `exact == true` means the bound came from the locally identified block or
// from the native manager. `exact == false` is a hard cap on our own accesses,
// not a claim that the container really has that many slots. No accessor is
// ever called beyond `slots`.
struct ContainerBounds {
    int slots = 0;
    bool exact = false;

    [[nodiscard]] bool accessible() const { return slots > 0; }
};

class ContainerScreenController {
public:
    // The UI collection the chest grid is bound to (vanilla chest_screen.json
    // and pocket_containers.json both use this name).
    static constexpr const char* ContainerCollection = "container_items";
    // Defensive upper bound for unknown/server-provided screens. A vanilla
    // double chest is 54 slots; no scan or auto-place ever exceeds this cap.
    static constexpr int MaxContainerSlots = 54;

    ContainerScreenController() = default;
    explicit ContainerScreenController(void* nativeController)
        : m_controller(nativeController) {}

    [[nodiscard]] bool valid() const { return m_controller != nullptr; }
    [[nodiscard]] void* native() const { return m_controller; }

    // True when the native stack and quick-move entry points could be resolved.
    static bool available();

    // Copies/inspects the stack bound to (collection, slot). Returns an empty
    // ItemStack when the controller is invalid, the slot is outside the hard
    // cap or the get-stack native function could not be resolved.
    [[nodiscard]] ItemStack stack(const std::string& collection, int slot) const;

    // Performs the game's own shift-click quick-move. Returns false when the
    // entry point is unavailable; it never fabricates a success result.
    bool autoPlace(const std::string& collection, int slot) const;

    // Determines the slot bound for `collection`. The native manager's
    // non-virtual getContainerSize is used when its symbol is available; a
    // locally identified block supplies its exact bound separately in
    // ChestStealer. Otherwise the returned bound is only the hard scan cap.
    [[nodiscard]] ContainerBounds bounds(const std::string& collection) const;

    // Asks the game to close its container screen through the validated
    // ContainerManagerController::closeContainers() virtual. Returns false
    // when the manager/collection/vtable cannot be validated.
    bool close() const;

private:
    void* m_controller = nullptr;
};

} // namespace bedrocktools::sdk
