// Host test for the Sodium module's frame pacing and adaptive quality
// (src/modules/performance/sodium_adaptive.hpp).
//
// Both are pure functions of elapsed time and measured frame rates, so they
// are tested without game memory, hooks or a clock.
//
// Build: g++ -std=c++20 -Wall -Wextra -O1 -I src -I include
//        tests/sodium_adaptive_test.cpp -o /tmp/sodium_adaptive_test
// Run:   /tmp/sodium_adaptive_test

#include <cmath>
#include <cstdio>

#include "modules/performance/sodium_adaptive.hpp"

namespace {

int g_failures = 0;

void check(bool condition, const char* message) {
    if (condition) {
        std::printf("  ok   %s\n", message);
    } else {
        std::printf("  FAIL %s\n", message);
        ++g_failures;
    }
}

bool near(double a, double b, double epsilon = 1e-9) {
    return std::fabs(a - b) <= epsilon;
}

} // namespace

int main() {
    std::printf("frame cap\n");
    check(near(sodium::frameWaitSeconds(0, 0.004), 0.0), "no cap never waits");
    check(near(sodium::frameWaitSeconds(-60, 0.004), 0.0), "a negative cap never waits");
    check(near(sodium::frameWaitSeconds(60, 0.0), 1.0 / 60.0), "a frame that took no time waits the whole budget");
    check(near(sodium::frameWaitSeconds(60, 0.004), 1.0 / 60.0 - 0.004), "the time already spent is taken off");
    check(near(sodium::frameWaitSeconds(60, 1.0 / 60.0), 0.0), "a frame that used the whole budget does not wait");
    check(near(sodium::frameWaitSeconds(60, 0.5), 0.0), "a slow frame is never delayed");
    check(near(sodium::frameWaitSeconds(30, 0.010), 1.0 / 30.0 - 0.010), "a 30 FPS cap waits longer");
    check(near(sodium::frameWaitSeconds(120, 0.004), 1.0 / 120.0 - 0.004), "a 120 FPS cap waits less");
    check(near(sodium::frameWaitSeconds(60, NAN), 0.0), "an unusable elapsed time never waits");
    check(near(sodium::frameWaitSeconds(60, -1.0), 0.0), "a negative elapsed time never waits");

    std::printf("adaptive controller\n");
    {
        sodium::AutoController controller;
        check(controller.update(20.0, 40) == 0, "one slow second does not change the level yet");
        check(controller.update(20.0, 40) == 1, "two slow seconds step down one level");
        check(controller.update(20.0, 40) == 1, "the next slow second starts counting again");
        check(controller.update(20.0, 40) == 2, "two more slow seconds step down again");
    }
    {
        sodium::AutoController controller;
        check(controller.update(45.0, 40) == 0 && controller.lowSeconds == 0, "a frame rate inside the band holds");
        check(controller.update(45.0, 40) == 0 && controller.lowSeconds == 0, "a frame rate inside the band keeps holding");
        check(controller.update(30.0, 40) == 0 && controller.lowSeconds == 1, "a slow second starts counting");
        check(controller.update(45.0, 40) == 0 && controller.lowSeconds == 0, "a second inside the band resets the count");
        check(controller.update(50.0, 40) == 0 && controller.highSeconds == 0, "a frame rate just above the threshold is still inside the band");
        check(controller.update(60.0, 40) == 0 && controller.highSeconds == 1, "a fast second starts counting");
        check(controller.update(45.0, 40) == 0 && controller.highSeconds == 0, "and a second inside the band resets it");
    }
    {
        sodium::AutoController controller;
        for (int i = 0; i < 40; ++i) controller.update(5.0, 40);
        check(controller.level == sodium::kAutoMaxLevel, "a sustained low frame rate bottoms out at the lowest level");
        for (int i = 0; i < 40; ++i) controller.update(200.0, 40);
        check(controller.level == 0, "a sustained high frame rate returns to the player's settings");
    }
    {
        sodium::AutoController controller;
        controller.update(20.0, 40);
        controller.update(20.0, 40);
        check(controller.level == 1, "the level steps down");
        controller.update(200.0, 40);
        check(controller.level == 1, "one fast second does not step up yet");
        controller.update(200.0, 40);
        check(controller.level == 0, "two fast seconds step back up");
        controller.update(20.0, 40);
        controller.update(20.0, 40);
        controller.reset();
        check(controller.level == 0 && controller.lowSeconds == 0 && controller.highSeconds == 0,
              "reset clears the controller");
    }
    {
        sodium::AutoController controller;
        for (int i = 0; i < 20; ++i) {
            controller.update(i % 2 == 0 ? 20.0 : 60.0, 40);
        }
        check(controller.level == 0, "a frame rate alternating around the threshold does not oscillate");
    }
    {
        sodium::AutoController controller;
        check(controller.update(NAN, 40) == 0 && controller.update(0.0, 40) == 0 && controller.update(-5.0, 40) == 0,
              "unusable frame rates are ignored");
        check(controller.update(20.0, 0) == 0 && controller.lowSeconds == 0, "a disabled threshold is ignored");
    }

    std::printf("quality levels\n");
    check(near(sodium::autoDistanceCap(0, 128.0f), 0.0f), "level 0 adds no limit");
    check(near(sodium::autoDistanceCap(1, 128.0f), 96.0f), "level 1 draws three quarters of the distance");
    check(near(sodium::autoDistanceCap(2, 128.0f), 128.0f * 0.55f), "level 2 draws a bit more than half");
    check(near(sodium::autoDistanceCap(4, 128.0f), 128.0f * 0.3f), "the lowest level draws 30 percent");
    check(near(sodium::autoDistanceCap(9, 128.0f), 128.0f * 0.3f), "a level beyond the table is clamped");
    check(near(sodium::autoDistanceCap(4, 40.0f), 24.0f), "the limit never drops below 24 blocks");
    check(near(sodium::autoDistanceCap(4, 16.0f), 16.0f), "a limit already below the floor is left alone");
    check(near(sodium::autoDistanceCap(3, 0.0f), 0.0f), "no distance setting means no limit");
    check(near(sodium::autoDistanceCap(3, -5.0f), 0.0f), "a negative distance means no limit");
    for (int level = 2; level <= sodium::kAutoMaxLevel; ++level) {
        check(sodium::autoDistanceCap(level, 128.0f) < sodium::autoDistanceCap(level - 1, 128.0f),
              "each level draws less than the one before");
    }
    check(sodium::autoEntityBudget(0) == 0 && sodium::autoEntityBudget(2) == 0, "the first levels add no budget");
    check(sodium::autoEntityBudget(3) == sodium::kAutoBudgetEntities, "the budget starts at level 3");
    check(sodium::autoEntityBudget(4) == sodium::kAutoBudgetEntities, "the budget stays at the lowest level");
    check(sodium::kBudgetDistance >= sodium::kAutoMinDistance, "the budget keeps at least the adaptive floor");

    std::printf("\n%s\n", g_failures == 0 ? "all sodium adaptive checks passed" : "sodium adaptive checks FAILED");
    return g_failures == 0 ? 0 : 1;
}
