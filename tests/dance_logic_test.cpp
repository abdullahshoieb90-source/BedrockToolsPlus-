// Pure tests for the procedural dance pose solver.
// Build via ./scripts/run_tests.sh.

#include "modules/player/dance_logic.hpp"

#include <cassert>
#include <cmath>
#include <iostream>
#include <string_view>

namespace {

bool near(float a, float b, float epsilon = 1e-4f) {
    return std::abs(a - b) <= epsilon;
}

void testEveryDanceIsFiniteAndBounded() {
    using namespace bedrocktools::dance;
    for (const auto& dance : kDances) {
        for (float speed : {0.25f, 1.0f, 2.5f}) {
            for (int i = 0; i < 400; ++i) {
                const float time = static_cast<float>(i) * 0.037f;
                const auto pose = poseAt(dance.id, time, speed);
                assert(std::isfinite(pose.yawOffsetDeg));
                assert(std::isfinite(pose.pitchOffsetDeg));
                assert(std::isfinite(pose.sideOffset));
                assert(std::isfinite(pose.forwardOffset));
                assert(std::isfinite(pose.yOffset));
                assert(std::abs(pose.yawOffsetDeg) <= 180.0f);
                assert(std::abs(pose.pitchOffsetDeg) <= 30.0f);
                assert(std::abs(pose.sideOffset) <= 0.10f);
                assert(std::abs(pose.forwardOffset) <= 0.10f);
                assert(pose.yOffset >= 0.0f && pose.yOffset <= 0.35f);
            }
        }
    }
}

void testDancesHaveDistinctMotion() {
    using namespace bedrocktools::dance;
    const auto spin = poseAt(DanceId::Spin, 0.35f, 1.0f);
    const auto headbang = poseAt(DanceId::Headbang, 0.10f, 1.0f);
    const auto robot = poseAt(DanceId::Robot, 0.35f, 1.0f);
    const auto bounce = poseAt(DanceId::Bounce, 0.35f, 1.0f);

    assert(std::abs(spin.yawOffsetDeg) > 20.0f);
    assert(headbang.pitchOffsetDeg > 0.0f);
    assert(std::abs(robot.yawOffsetDeg) > 1.0f);
    assert(bounce.yOffset > 0.05f);
    assert(!near(spin.yawOffsetDeg, robot.yawOffsetDeg));
    assert(!near(headbang.pitchOffsetDeg, bounce.pitchOffsetDeg));
}

void testSpeedAndInvalidInputs() {
    using namespace bedrocktools::dance;
    const auto normal = poseAt(DanceId::Spin, 0.5f, 1.0f);
    const auto fast = poseAt(DanceId::Spin, 0.5f, 2.0f);
    assert(!near(normal.yawOffsetDeg, fast.yawOffsetDeg));

    const auto none = poseAt(DanceId::None, 1.0f, 1.0f);
    const auto invalid = poseAt(static_cast<DanceId>(99), 1.0f, 1.0f);
    const auto badTime = poseAt(DanceId::Spin, std::nanf(""), 1.0f);
    assert(none.isIdentity());
    assert(invalid.isIdentity());
    assert(badTime.isIdentity());

    // Nonsense speed falls back to 1.0 instead of producing NaN poses.
    assert(near(poseAt(DanceId::Bounce, 0.2f, 0.0f).yOffset,
                poseAt(DanceId::Bounce, 0.2f, 1.0f).yOffset));
}

void testLabelsCoverTheMenu() {
    using namespace bedrocktools::dance;
    assert(kDances.size() == 4);
    for (const auto& dance : kDances) {
        assert(definition(dance.id) == &dance);
        assert(dance.label && dance.label[0] != '\0');
        assert(std::string_view(label(dance.id)) == dance.label);
    }
    assert(std::string_view(label(DanceId::None)) == "Stop");
}

} // namespace

int main() {
    testEveryDanceIsFiniteAndBounded();
    testDancesHaveDistinctMotion();
    testSpeedAndInvalidInputs();
    testLabelsCoverTheMenu();
    std::cout << "[PASS] procedural dance poses are finite, distinct and menu-complete\n";
}
