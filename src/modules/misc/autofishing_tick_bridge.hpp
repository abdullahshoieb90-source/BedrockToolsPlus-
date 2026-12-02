#pragma once

#include "autofishing.hpp"

#include <bedrocktools/events/EventBus.hpp>
#include <memory>
#include <mutex>

// Adapter for the project's *existing* LocalPlayerTick event. This does not
// install a new game hook. It is deliberately not instantiated by the registry
// until a verified Android Platform exists. The bus and module must outlive the
// bridge. Destroy the bridge before the module or bus.
class AutoFishingTickBridge {
public:
    AutoFishingTickBridge(bedrocktools::events::EventBus& bus, AutoFishingModule& module)
        : mBus(bus), mState(std::make_shared<State>()) {
        mState->module = &module;
        auto state = mState;
        mSubscription = mBus.subscribe<bedrocktools::events::LocalPlayerTickEvent>(
            [state](auto& event) {
                std::lock_guard lock(state->mutex);
                if (state->module) state->module->onPlayerTick(event.player);
            });
    }

    AutoFishingTickBridge(const AutoFishingTickBridge&) = delete;
    AutoFishingTickBridge& operator=(const AutoFishingTickBridge&) = delete;
    AutoFishingTickBridge(AutoFishingTickBridge&&) = delete;
    AutoFishingTickBridge& operator=(AutoFishingTickBridge&&) = delete;

    ~AutoFishingTickBridge() {
        // EventBus publishes snapshots, so unsubscribe alone cannot prevent an
        // already copied callback. Null under the same lock used by callbacks.
        {
            std::lock_guard lock(mState->mutex);
            mState->module = nullptr;
        }
        mBus.unsubscribe(mSubscription);
    }

private:
    struct State {
        std::mutex mutex;
        AutoFishingModule* module = nullptr;
    };
    bedrocktools::events::EventBus& mBus;
    std::shared_ptr<State> mState;
    bedrocktools::events::Subscription mSubscription = 0;
};
