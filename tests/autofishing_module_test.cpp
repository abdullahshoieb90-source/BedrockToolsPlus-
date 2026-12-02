#include "modules/misc/autofishing.hpp"
#include "modules/misc/autofishing_tick_bridge.hpp"

#include <atomic>
#include <cassert>
#include <iostream>
#include <memory>
#include <thread>
#include <vector>

using namespace autofishing;
using namespace bedrocktools::events;

class FakePlatform final : public Platform {
public:
    Frame frame{{1, 2, 3}, {1000, false, true, true, true, HookState::Owned, 42},
                ScreenState::Gameplay, {HeldItem::FishingRod, true, true, 20, 100}};
    bool available = true;
    bool sendOk = true;
    unsigned observations = 0;
    void* lastPlayer = nullptr;
    std::vector<Action> actions;
    bool observe(void* player, Frame& out) noexcept override {
        ++observations;
        lastPlayer = player;
        if (!available) return false;
        out = frame;
        return true;
    }
    bool useRod(void* player, Action action, const Frame&) noexcept override {
        assert(player == lastPlayer);
        actions.push_back(action);
        return sendOk;
    }
};

int main() {
    int playerStorage = 0;
    void* player = &playerStorage;
    AutoFishingModule unavailable;
    unavailable.setMasterEnabled(true);
    unavailable.onPlayerTick(player);
    assert(unavailable.phase() == Phase::Off);

    FakePlatform fake;
    AutoFishingModule module(&fake);
    EventBus bus;
    {
        AutoFishingTickBridge bridge(bus, module);
        LocalPlayerTickEvent event{reinterpret_cast<bedrocktools::sdk::Player*>(player)};
        bus.publish(event);
        assert(fake.actions.empty() && fake.observations == 0);
        module.setMasterEnabled(true);
        bus.publish(event);
        assert(fake.lastPlayer == player && module.phase() == Phase::Waiting);
        auto bite = BiteEvent{fake.frame.session, 42, module.epoch(), 1000};
        auto wrong = bite; wrong.hookId = 77;
        module.postBite(wrong);
        bus.publish(event);
        assert(module.phase() == Phase::Waiting);
        module.postBite(bite);
        module.postBite(bite); // duplicate ignored when queue is consumed
        fake.frame.observation.nowMs = 1150;
        bus.publish(event);
        assert(fake.actions.size() == 1 && fake.actions[0] == Action::Reel);
        bus.publish(event);
        assert(fake.actions.size() == 1);
        fake.frame.observation.nowMs = 1200;
        fake.frame.observation.hook = HookState::Absent;
        fake.frame.observation.hookId = 0;
        bus.publish(event);
        fake.frame.observation.nowMs = 1700;
        bus.publish(event);
        assert(fake.actions.size() == 2 && fake.actions[1] == Action::Cast);
        fake.frame.observation.nowMs = 1800;
        fake.frame.observation.hook = HookState::Owned;
        fake.frame.observation.hookId = 43;
        bus.publish(event);
        assert(module.phase() == Phase::Waiting && module.epoch() != bite.epoch);
        module.postBite(bite);
        bus.publish(event);
        assert(module.phase() == Phase::Waiting);

        fake.frame.session.rod = 4;
        bus.publish(event);
        assert(module.phase() == Phase::Off && fake.actions.size() == 2);
        fake.frame.session.rod = 3;
        bus.publish(event);
        assert(module.phase() == Phase::Off);

        module.setMasterEnabled(false);
        module.setMasterEnabled(true);
        bus.publish(event);
        bite = {fake.frame.session, 43, module.epoch(), 1800};
        module.postBite(bite);
        fake.frame.observation.nowMs = 1950;
        fake.sendOk = false;
        bus.publish(event);
        assert(module.phase() == Phase::Off && fake.actions.size() == 3);
        fake.sendOk = true;
        bus.publish(event);
        assert(module.phase() == Phase::Off && fake.actions.size() == 3);

        module.setMasterEnabled(false);
        module.setMasterEnabled(true);
        fake.frame.observation.inputPathVerified = false;
        bus.publish(event);
        assert(module.phase() == Phase::Off && fake.actions.size() == 3);
        fake.frame.observation.inputPathVerified = true;
        bus.publish(event);
        assert(module.phase() == Phase::Waiting);
        fake.available = false;
        bus.publish(event);
        assert(module.phase() == Phase::Off && fake.actions.size() == 3);
        fake.available = true;
        bus.publish(event);
        assert(module.phase() == Phase::Off);

        // Overflow stops, clears the queue, and cannot resume without a toggle.
        module.setMasterEnabled(false);
        module.setMasterEnabled(true);
        bus.publish(event);
        bite = {fake.frame.session, 43, module.epoch(), fake.frame.observation.nowMs};
        for (int i = 0; i < 65; ++i) module.postBite(bite);
        assert(module.phase() == Phase::Off);
        bus.publish(event);
        assert(fake.actions.size() == 3 && module.phase() == Phase::Off);
        // A null player never reaches the platform and stops the active session.
        module.setMasterEnabled(false);
        module.setMasterEnabled(true);
        bus.publish(event);
        assert(module.phase() == Phase::Waiting);
        const auto calls = fake.observations;
        LocalPlayerTickEvent invalid{nullptr};
        bus.publish(invalid);
        assert(module.phase() == Phase::Off && fake.observations == calls);
    }
    const auto calls = fake.observations;
    LocalPlayerTickEvent event{reinterpret_cast<bedrocktools::sdk::Player*>(player)};
    bus.publish(event);
    assert(fake.observations == calls); // disconnected, no dangling callback
    module.setMasterEnabled(false);

    // Reject uncertain, broken, almost broken, wrong-hand and wrong-item rods.
    RodEvidence rod{HeldItem::FishingRod, true, true, 20, 100};
    assert(rod.usable());
    rod.durabilityKnown = false; assert(!rod.usable()); rod.durabilityKnown = true;
    rod.selectedMainHand = false; assert(!rod.usable()); rod.selectedMainHand = true;
    rod.item = HeldItem::Unknown; assert(!rod.usable());
    rod.item = HeldItem::Other; assert(!rod.usable()); rod.item = HeldItem::FishingRod;
    rod.damage = -1; assert(!rod.usable());
    rod.damage = 92; assert(!rod.usable());
    rod.damage = 100; assert(!rod.usable());
    rod.damage = 101; assert(!rod.usable());
    rod.damage = 91; assert(rod.usable());
    rod.maxDurability = 0; assert(!rod.usable());

    FakePlatform guardPlatform;
    AutoFishingModule guard(&guardPlatform);
    guardPlatform.frame.screen = ScreenState::Unknown;
    guard.setMasterEnabled(true);
    guard.onPlayerTick(player);
    assert(guard.phase() == Phase::Off && guardPlatform.actions.empty());
    guardPlatform.frame.screen = ScreenState::Gameplay;
    guardPlatform.frame.rod.durabilityKnown = false;
    guard.onPlayerTick(player);
    assert(guard.phase() == Phase::Off);
    guardPlatform.frame.rod.durabilityKnown = true;
    guard.onPlayerTick(player);
    assert(guard.phase() == Phase::Waiting);
    guard.postBite({guardPlatform.frame.session, 42, guard.epoch(), 1000});
    guardPlatform.frame.observation.nowMs = 1150;
    guardPlatform.frame.screen = ScreenState::Other;
    guard.onPlayerTick(player);
    assert(guard.phase() == Phase::Off && guardPlatform.actions.empty());
    guardPlatform.frame.screen = ScreenState::Gameplay;
    guard.onPlayerTick(player);
    assert(guard.phase() == Phase::Off); // no automatic rearming
    guard.setMasterEnabled(false);
    guard.setMasterEnabled(true);
    guard.onPlayerTick(player);
    assert(guard.phase() == Phase::Waiting);
    guard.postBite({guardPlatform.frame.session, 42, guard.epoch(), 1150});
    guardPlatform.frame.observation.nowMs = 1300;
    guardPlatform.frame.rod.damage = 92;
    guard.onPlayerTick(player);
    assert(guard.phase() == Phase::Off && guardPlatform.actions.empty());
    guard.setMasterEnabled(false);

    // A callback already copied by EventBus must remain safe if the bridge is
    // disconnected while another thread is publishing ticks.
    FakePlatform concurrentPlatform;
    AutoFishingModule concurrentModule(&concurrentPlatform);
    concurrentModule.setMasterEnabled(true);
    EventBus concurrentBus;
    auto bridge = std::make_unique<AutoFishingTickBridge>(concurrentBus, concurrentModule);
    std::atomic<bool> running{true};
    std::atomic<bool> started{false};
    std::thread publisher([&] {
        LocalPlayerTickEvent tick{reinterpret_cast<bedrocktools::sdk::Player*>(player)};
        concurrentBus.publish(tick);
        started.store(true, std::memory_order_release);
        while (running.load(std::memory_order_acquire)) concurrentBus.publish(tick);
    });
    while (!started.load(std::memory_order_acquire)) std::this_thread::yield();
    bridge.reset();
    running.store(false, std::memory_order_release);
    publisher.join();
    const auto observationsAfterDisconnect = concurrentPlatform.observations;
    concurrentBus.publish(event);
    assert(concurrentPlatform.observations == observationsAfterDisconnect);
    concurrentModule.setMasterEnabled(false);
    std::cout << "Auto fishing module tests passed\n";
}
