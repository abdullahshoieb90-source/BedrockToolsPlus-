// Host tests for DanceModule's launcher buttons, config and render-scoped
// visual transform. Build via ./scripts/run_tests.sh.

#include "modules/player/dance.cpp"

#include <bedrocktools/events/Events.hpp>
#include <bedrocktools/events/EventBus.hpp>

#include <array>
#include <cassert>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <thread>

namespace {

namespace off = bedrocktools::sdk::offsets;
using bedrocktools::sdk::Vec2;
using bedrocktools::sdk::Vec3;

struct FakeStateVector {
    Vec3 position{};
    Vec3 previousPosition{};
};

struct FakeActor {
    alignas(8) std::array<std::byte, off::Actor::mStateVectorComponent> prefix{};
    void* stateVector = nullptr;
    void* aabbComponent = nullptr;
    void* rotationComponent = nullptr;
};

static_assert(offsetof(FakeActor, stateVector) == off::Actor::mStateVectorComponent);
static_assert(offsetof(FakeActor, aabbComponent) ==
              off::Actor::mStateVectorComponent + off::BuiltInActorComponents::mAABBShapeComponent);
static_assert(offsetof(FakeActor, rotationComponent) == off::Actor::mActorRotationComponent);

constexpr const char* kMenuId = "bedrocktoolsplus.Dance.Menu";
constexpr const char* kSpinId = "bedrocktoolsplus.Dance.Spin";
constexpr const char* kRobotId = "bedrocktoolsplus.Dance.Robot";
constexpr const char* kStopId = "bedrocktoolsplus.Dance.Stop";

bool near(float a, float b) { return std::abs(a - b) < 1e-5f; }

void testButtonsOpenListAndPlayLocalDances() {
    auto& registry = pl::modmenu::fakeButtons();
    registry.reset();
    bedrocktools::events::bus().clear();

    {
        DanceModule mod;
        mod.moduleId = "bedrocktoolsplus.Dance";
        mod.onInit();
        mod.onMenuRegistered();

        assert(registry.find(kMenuId) != nullptr);
        assert(registry.find(kSpinId) == nullptr);

        // The screen button is useful even before the module is enabled: the
        // first tap enables it and opens the dance list.
        assert(registry.fire(kMenuId));
        assert(mod.enabled);
        assert(mod.menuOpen());
        assert(registry.find(kSpinId) != nullptr);
        assert(registry.find(kRobotId) != nullptr);
        assert(registry.find(kStopId) != nullptr);

        assert(registry.fire(kSpinId));
        assert(mod.activeDance() == bedrocktools::dance::DanceId::Spin);
        assert(registry.find(kSpinId)->icon.find("#7CFF7C") != std::string::npos);

        // Tapping the active dance again is the quick stop gesture.
        assert(registry.fire(kSpinId));
        assert(mod.activeDance() == bedrocktools::dance::DanceId::None);

        assert(registry.fire(kRobotId));
        assert(mod.activeDance() == bedrocktools::dance::DanceId::Robot);
        assert(registry.fire(kStopId));
        assert(mod.activeDance() == bedrocktools::dance::DanceId::None);

        assert(registry.fire(kMenuId));
        assert(!mod.menuOpen());
        assert(registry.find(kSpinId) == nullptr);
        assert(registry.find(kMenuId) != nullptr);

        assert(mod.onMenuConfigChanged("showScreenButton", "false"));
        assert(registry.find(kMenuId) == nullptr);
    }

    registry.reset();
    bedrocktools::events::bus().clear();
    std::cout << "[PASS] Dance screen button opens the list and controls local dances\n";
}

void testConfigRoundTripAndClamps() {
    auto& registry = pl::modmenu::fakeButtons();
    registry.reset();
    bedrocktools::events::bus().clear();

    {
        DanceModule mod;
        mod.moduleId = "bedrocktoolsplus.Dance";
        mod.onInit();

        assert(mod.onMenuConfigChanged("danceSpeed", "2.5"));
        assert(near(mod.danceSpeed, 2.5f));
        assert(mod.onMenuConfigChanged("buttonScale", "99"));
        assert(near(mod.buttonScale, overlaytoggle::kMaxScale));
        assert(mod.onMenuConfigChanged("buttonOpacity", "0"));
        assert(near(mod.buttonOpacity, overlaystyle::kMinOpacity));

        nlohmann::json saved;
        mod.saveConfig(saved);
        assert(saved["danceSpeed"].get<float>() == 2.5f);
        assert(saved["showScreenButton"].get<bool>());

        DanceModule restored;
        restored.moduleId = "bedrocktoolsplus.Dance";
        restored.onInit();
        restored.loadConfig(saved);
        assert(near(restored.danceSpeed, 2.5f));
        assert(near(restored.buttonScale, overlaytoggle::kMaxScale));
        assert(near(restored.buttonOpacity, overlaystyle::kMinOpacity));
    }

    registry.reset();
    bedrocktools::events::bus().clear();
    std::cout << "[PASS] Dance settings round-trip and clamp to launcher-safe values\n";
}

void testRenderPoseIsAppliedAndRestored() {
    auto& registry = pl::modmenu::fakeButtons();
    registry.reset();
    auto& bus = bedrocktools::events::bus();
    bus.clear();

    {
        DanceModule mod;
        mod.moduleId = "bedrocktoolsplus.Dance";
        mod.onInit();
        mod.setMasterEnabled(true);

        FakeStateVector state{{10.0f, 64.0f, 20.0f}, {9.75f, 64.0f, 19.5f}};
        Vec2 rotation{3.0f, 40.0f};
        FakeActor actor{};
        actor.stateVector = &state;
        actor.rotationComponent = &rotation;
        mod.onLocalPlayerTick(&actor);

        mod.startDance(bedrocktools::dance::DanceId::Spin);
        std::this_thread::sleep_for(std::chrono::milliseconds(120));
        mod.onFrame();
        assert(!mod.currentPose().isIdentity());

        const Vec2 originalRotation = rotation;
        const Vec3 originalPosition = state.position;
        const Vec3 originalPrevious = state.previousPosition;

        bedrocktools::events::ActorRenderEvent before{
            bedrocktools::events::ActorRenderPhase::Before, nullptr, &actor};
        bus.publish(before);
        assert(!near(rotation.y, originalRotation.y));
        assert(!near(state.position.y, originalPosition.y));

        bedrocktools::events::ActorRenderEvent after{
            bedrocktools::events::ActorRenderPhase::After, nullptr, &actor};
        bus.publish(after);
        assert(near(rotation.x, originalRotation.x));
        assert(near(rotation.y, originalRotation.y));
        assert(near(state.position.x, originalPosition.x));
        assert(near(state.position.y, originalPosition.y));
        assert(near(state.position.z, originalPosition.z));
        assert(near(state.previousPosition.x, originalPrevious.x));
        assert(near(state.previousPosition.y, originalPrevious.y));
        assert(near(state.previousPosition.z, originalPrevious.z));

        // A duplicate Before event for the same nested draw must not save the
        // already-danced transform as the new baseline.
        bedrocktools::events::ActorRenderEvent duplicateBefore{
            bedrocktools::events::ActorRenderPhase::Before, nullptr, &actor};
        bus.publish(duplicateBefore);
        assert(near(rotation.y, originalRotation.y + mod.currentPose().yawOffsetDeg));

        bedrocktools::events::ActorRenderEvent duplicateAfter{
            bedrocktools::events::ActorRenderPhase::After, nullptr, &actor};
        bus.publish(duplicateAfter);
        assert(near(rotation.x, originalRotation.x));
        assert(near(rotation.y, originalRotation.y));

        // A different actor is never transformed.
        FakeStateVector otherState{{0.0f, 70.0f, 0.0f}, {0.0f, 70.0f, 0.0f}};
        Vec2 otherRotation{0.0f, 0.0f};
        FakeActor other{};
        other.stateVector = &otherState;
        other.rotationComponent = &otherRotation;
        bedrocktools::events::ActorRenderEvent otherBefore{
            bedrocktools::events::ActorRenderPhase::Before, nullptr, &other};
        bus.publish(otherBefore);
        assert(near(otherRotation.y, 0.0f));
        assert(near(otherState.position.y, 70.0f));

        mod.setMasterEnabled(false);
        assert(mod.activeDance() == bedrocktools::dance::DanceId::None);
        assert(mod.currentPose().isIdentity());
    }

    registry.reset();
    bus.clear();
    std::cout << "[PASS] Dance pose is render-scoped and restores the real player transform\n";
}

} // namespace

int main() {
    testButtonsOpenListAndPlayLocalDances();
    testConfigRoundTripAndClamps();
    testRenderPoseIsAppliedAndRestored();
}
