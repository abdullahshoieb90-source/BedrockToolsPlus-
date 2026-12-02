#pragma once

#include "../Module.hpp"
#include <bedrocktools/events/EventBus.hpp>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>

// Explicitly opt-in, UI-event-only diagnostics; not ChestStealer.
// No native game data is dereferenced, and no items are transferred.
class ChestDiagnosticsModule final : public Module {
public:
    ChestDiagnosticsModule();
    ~ChestDiagnosticsModule() override;
    void onInit() override;
    void onEnable() override;
    void onDisable() override;
    void onFrame() override;
private:
    struct State {
        std::mutex mutex;
        bool active = false;
        std::uint32_t opens = 0, closes = 0, selections = 0;
        // A bounded event sequence, for a screenshot. O = generic container
        // open, C = close, S = slot-selection event. It is not server traffic.
        char events[33]{};
        std::size_t length = 0;
        bool overflow = false;
        void append(char event) noexcept;
    };
    std::shared_ptr<State> mState;
    bool mInitialized = false;
};
