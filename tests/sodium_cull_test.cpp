// Unit tests for the Sodium culling math (src/modules/performance/sodium_cull.hpp).
//
// The header is pure: a camera, a box, a settings snapshot and an optional
// solid-block query go in, a Draw / Cull* decision comes out. These tests pin
// the two properties that matter to a player - anything that could be on
// screen is drawn, and the fail-open rules never answer "cull" for input the
// module could not read.
//
// Build: g++ -std=c++20 -Wall -Wextra -O1 -I src -I include tests/sodium_cull_test.cpp
// Run:   ./a.out

#include "modules/performance/sodium_cull.hpp"

#include <cmath>
#include <cstdio>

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

bool near(float a, float b, float epsilon = 1e-3f) {
    return std::fabs(a - b) <= epsilon;
}

using namespace sodium;

// Camera at (0, 64, 0) looking along +Z (yaw 0, pitch 0).
Camera cameraLookingPlusZ(float fovDegrees = 70.0f) {
    Camera camera;
    camera.position = Vec3{0.0f, 64.0f, 0.0f};
    camera.forward = lookDirection(0.0f, 0.0f);
    frustumHalfAngles(fovDegrees, camera.verticalHalfFov, camera.horizontalHalfFov);
    return camera;
}

// A 0.6 x 1.8 x 0.6 box standing on (x, y, z).
Box boxAt(float x, float y, float z) {
    return Box{Vec3{x - 0.3f, y, z - 0.3f}, Vec3{x + 0.3f, y + 1.8f, z + 0.3f}};
}

// A slab of solid blocks: every voxel with zMin <= z < zMax and y < yTop.
struct Slab {
    int zMin;
    int zMax;
    int yTop;
};

bool slabSolid(const void* context, int /*x*/, int y, int z) {
    const auto* slab = static_cast<const Slab*>(context);
    return z >= slab->zMin && z < slab->zMax && y < slab->yTop;
}

World slabWorld(const Slab& slab) {
    World world;
    world.context = &slab;
    world.isSolid = &slabSolid;
    return world;
}

Decision decideFor(const Camera& camera, const Settings& settings, const Box& box, float motion = 0.0f,
                   bool local = false, bool player = false, const World& world = World{}, int budget = 4096) {
    RayBudget rayBudget{budget};
    return decide(camera, settings, world, box, motion, local, player, rayBudget);
}

void testLookDirection() {
    std::printf("lookDirection / perspectiveForward\n");
    const Vec3 south = lookDirection(0.0f, 0.0f);
    check(near(south.x, 0.0f) && near(south.y, 0.0f) && near(south.z, 1.0f), "yaw 0 looks along +Z");
    const Vec3 west = lookDirection(90.0f, 0.0f);
    check(near(west.x, -1.0f) && near(west.y, 0.0f) && near(west.z, 0.0f), "yaw 90 looks along -X");
    const Vec3 north = lookDirection(180.0f, 0.0f);
    check(near(north.x, 0.0f) && near(north.z, -1.0f), "yaw 180 looks along -Z");
    const Vec3 down = lookDirection(0.0f, 90.0f);
    check(near(down.y, -1.0f), "pitch 90 looks down");
    const Vec3 up = lookDirection(0.0f, -90.0f);
    check(near(up.y, 1.0f), "pitch -90 looks up");
    check(near(length(lookDirection(37.0f, -21.0f)), 1.0f), "the look vector is a unit vector");

    const Vec3 front = perspectiveForward(south, 2);
    check(near(front.x, 0.0f) && near(front.y, 0.0f) && near(front.z, -1.0f), "third person front reverses the view");
    const Vec3 back = perspectiveForward(south, 1);
    check(near(back.z, 1.0f), "third person back keeps the view");
    check(near(perspectiveForward(south, 0).z, 1.0f), "first person keeps the view");

    std::printf("viewDirection\n");
    Vec3 view{};
    check(viewDirection(Vec3{0.0f, 64.0f, 0.0f}, Vec3{0.0f, 64.0f, 10.0f}, view) && near(view.x, 0.0f) &&
              near(view.y, 0.0f) && near(view.z, 1.0f),
          "a target straight ahead gives the +Z view vector");
    check(viewDirection(Vec3{0.0f, 64.0f, 0.0f}, Vec3{-4.0f, 68.0f, 0.0f}, view) && near(view.x, -0.7071f) &&
              near(view.y, 0.7071f) && near(view.z, 0.0f),
          "a target up and to the west gives a unit vector towards it");
    check(near(length(view), 1.0f), "the view vector is a unit vector");
    check(viewDirection(Vec3{0.0f, 64.0f, 0.0f}, Vec3{0.0f, 64.0f, -3.0f}, view) && near(view.z, -1.0f),
          "a target behind the camera reverses the view");
    Vec3 untouched{9.0f, 9.0f, 9.0f};
    check(!viewDirection(Vec3{0.0f, 64.0f, 0.0f}, Vec3{0.0f, 64.0f, 0.0f}, untouched) && near(untouched.x, 9.0f),
          "a target on the camera itself has no direction and is left untouched");
    check(!viewDirection(Vec3{0.0f, 64.0f, 0.0f}, Vec3{0.0f, 64.0f, 1e-4f}, untouched),
          "a target closer than a millimetre has no direction");
    check(!viewDirection(Vec3{0.0f, 64.0f, 0.0f}, Vec3{NAN, 64.0f, 1.0f}, untouched),
          "a target that is not a number has no direction");
    check(!viewDirection(Vec3{0.0f, 64.0f, 0.0f}, Vec3{0.0f, INFINITY, 1.0f}, untouched),
          "an infinite target has no direction");
}

void testFrustumAngles() {
    std::printf("frustumHalfAngles\n");
    float vertical = 0.0f;
    float horizontal = 0.0f;
    frustumHalfAngles(70.0f, vertical, horizontal);
    check(vertical > 35.0f * kDegToRad && vertical < 50.0f * kDegToRad, "default FOV is widened, not narrowed");
    check(horizontal > vertical, "the horizontal half-angle covers a wide aspect ratio");
    check(horizontal <= kMaxHalfFov, "half-angles stay below 90 degrees");

    float wideVertical = 0.0f;
    float wideHorizontal = 0.0f;
    frustumHalfAngles(110.0f, wideVertical, wideHorizontal);
    check(wideVertical > vertical && wideHorizontal > horizontal, "a wider FOV setting widens the frustum");
    check(wideVertical > 55.0f * kDegToRad, "FOV 110 still leaves room for the sprint boost");

    float unknownVertical = 0.0f;
    float unknownHorizontal = 0.0f;
    frustumHalfAngles(NAN, unknownVertical, unknownHorizontal);
    check(near(unknownVertical, wideVertical) && near(unknownHorizontal, wideHorizontal),
          "an unknown FOV falls back to the widest setting");

    float tinyVertical = 0.0f;
    float tinyHorizontal = 0.0f;
    frustumHalfAngles(-500.0f, tinyVertical, tinyHorizontal);
    check(tinyVertical >= 20.0f * kDegToRad && tinyHorizontal >= tinyVertical, "nonsense FOV values are clamped");

    Camera straightUp;
    straightUp.position = Vec3{0.0f, 64.0f, 0.0f};
    straightUp.forward = Vec3{0.0f, 1.0f, 0.0f};
    frustumHalfAngles(70.0f, straightUp.verticalHalfFov, straightUp.horizontalHalfFov);
    const Decision overhead = decideFor(straightUp, Settings{}, boxAt(0.0f, 70.0f, 2.0f));
    check(overhead == Decision::Draw, "looking straight up still tests the frustum (degenerate basis)");
    const Decision level = decideFor(straightUp, Settings{}, boxAt(0.0f, 64.0f, 30.0f));
    check(level == Decision::CullFrustum, "an actor at eye level is outside a straight-up view");
}

void testBoxValidation() {
    std::printf("validBox\n");
    check(validBox(boxAt(1.0f, 2.0f, 3.0f)), "a normal box is valid");
    Box inverted = boxAt(0.0f, 0.0f, 0.0f);
    inverted.max.x = inverted.min.x - 1.0f;
    check(!validBox(inverted), "an inverted box is rejected");
    Box nanBox = boxAt(0.0f, 0.0f, 0.0f);
    nanBox.min.y = NAN;
    check(!validBox(nanBox), "a NaN box is rejected");
    Box huge = boxAt(0.0f, 0.0f, 0.0f);
    huge.max.x = huge.min.x + 500.0f;
    check(!validBox(huge), "an absurdly large box is rejected");

    const Camera camera = cameraLookingPlusZ();
    check(decideFor(camera, Settings{}, nanBox) == Decision::Draw, "an unreadable box is drawn");
    check(decideFor(camera, Settings{}, inverted) == Decision::Draw, "an inverted box is drawn");
    check(decideFor(camera, Settings{}, huge) == Decision::Draw, "an absurd box is drawn");
}

void testFrustum() {
    std::printf("frustum\n");
    const Camera camera = cameraLookingPlusZ();
    Settings settings;

    check(decideFor(camera, settings, boxAt(0.0f, 64.0f, 20.0f)) == Decision::Draw, "an actor straight ahead is drawn");
    check(decideFor(camera, settings, boxAt(8.0f, 64.0f, 20.0f)) == Decision::Draw, "an actor off to the side is drawn");
    check(decideFor(camera, settings, boxAt(0.0f, 80.0f, 20.0f)) == Decision::Draw, "an actor above the view is drawn");
    check(decideFor(camera, settings, boxAt(0.0f, 64.0f, -30.0f)) == Decision::CullFrustum,
          "an actor behind the camera is culled");
    check(decideFor(camera, settings, boxAt(60.0f, 64.0f, 10.0f)) == Decision::CullFrustum,
          "an actor far outside the side plane is culled");
    check(decideFor(camera, settings, boxAt(0.0f, 64.0f, 0.5f)) == Decision::Draw,
          "an actor the camera is standing in is drawn");
    check(decideFor(camera, settings, boxAt(0.0f, 64.0f, -2.0f)) == Decision::Draw,
          "an actor right behind the camera is drawn (near keep)");
    check(decideFor(camera, settings, boxAt(0.0f, 64.0f, -6.0f)) == Decision::CullFrustum,
          "the near-keep radius is bounded");

    settings.frustum = false;
    check(decideFor(camera, settings, boxAt(0.0f, 64.0f, -30.0f)) == Decision::Draw,
          "frustum culling can be switched off");

    // A box sitting entirely outside the side plane is culled, but the same
    // box with the extra margin a fast projectile gets from its per-tick
    // motion reaches back across the plane and must stay drawn. The camera
    // looks along +Z with its right axis on -X, so the +X side plane is
    // x = z * tan(horizontalHalfFov), and a box is entirely outside it when
    // its nearest +X corner is past that line at the box's farthest z.
    Settings strict;
    strict.distance = false;
    const float margin = Settings{}.boxMargin;
    const float farZ = 40.0f + 0.3f + margin;
    const float planeX = farZ * std::tan(camera.horizontalHalfFov);
    const Box edge = boxAt(planeX + 1.0f + margin + 0.3f, 64.0f, 40.0f);
    check(decideFor(camera, strict, edge) == Decision::CullFrustum, "a box entirely beyond the side plane is culled");
    check(decideFor(camera, strict, edge, 3.0f) == Decision::Draw,
          "per-tick motion keeps a fast projectile drawn at the screen edge");
    // A box that only pokes through a plane is never culled: the corner on
    // the inside of the frustum is enough to keep it.
    const Box straddling = boxAt(planeX - 1.0f + margin + 0.3f, 64.0f, 40.0f);
    check(decideFor(camera, strict, straddling) == Decision::Draw, "a box straddling the side plane is drawn");

    Camera broken;
    broken.position = Vec3{0.0f, 64.0f, 0.0f};
    broken.forward = Vec3{0.0f, 0.0f, 0.0f};
    check(decideFor(broken, Settings{}, boxAt(0.0f, 64.0f, -30.0f)) == Decision::Draw,
          "a zero view vector draws everything");
    broken.forward = Vec3{0.0f, 0.0f, 5.0f};
    check(decideFor(broken, Settings{}, boxAt(0.0f, 64.0f, -30.0f)) == Decision::Draw,
          "a non-unit view vector draws everything");
}

void testDistance() {
    std::printf("distance\n");
    const Camera camera = cameraLookingPlusZ();
    Settings settings;
    settings.maxDistance = 128.0f;

    check(decideFor(camera, settings, boxAt(0.0f, 64.0f, 100.0f)) == Decision::Draw, "an actor inside the limit is drawn");
    check(decideFor(camera, settings, boxAt(0.0f, 64.0f, 300.0f)) == Decision::CullDistance,
          "an actor beyond the limit is culled");
    check(decideFor(camera, settings, boxAt(0.0f, 64.0f, 300.0f), 0.0f, false, true) == Decision::Draw,
          "another player is exempt from distance culling by default");
    settings.cullPlayers = true;
    check(decideFor(camera, settings, boxAt(0.0f, 64.0f, 300.0f), 0.0f, false, true) == Decision::CullDistance,
          "the player exemption can be switched off");
    settings.cullPlayers = false;

    settings.distance = false;
    check(decideFor(camera, settings, boxAt(0.0f, 64.0f, 300.0f)) == Decision::Draw,
          "distance culling can be switched off");
    settings.distance = true;

    // The limit is measured to the nearest point of the box, so a long body
    // (the ender dragon, a long minecart train) is not cut in half.
    const Box longBox{Vec3{-2.0f, 64.0f, 100.0f}, Vec3{2.0f, 68.0f, 140.0f}};
    check(decideFor(camera, settings, longBox) == Decision::Draw, "a long box reaching inside the limit is drawn");

    check(decideFor(camera, settings, boxAt(0.0f, 64.0f, -300.0f), 0.0f, true) == Decision::Draw,
          "the local player is never culled");
}

void testOcclusion() {
    std::printf("occlusion\n");
    const Camera camera = cameraLookingPlusZ();
    Settings settings;
    settings.occlusion = true;
    const Slab wall{10, 11, 1000};
    const World world = slabWorld(wall);

    check(decideFor(camera, settings, boxAt(0.0f, 64.0f, 20.0f), 0.0f, false, false, world) == Decision::CullOccluded,
          "an actor behind a solid wall is culled");
    check(decideFor(camera, settings, boxAt(0.0f, 64.0f, 5.0f), 0.0f, false, false, world) == Decision::Draw,
          "an actor in front of the wall is drawn");
    check(decideFor(camera, settings, boxAt(0.0f, 64.0f, 20.0f), 0.0f, false, false, World{}) == Decision::Draw,
          "without a world query nothing is occluded");

    settings.occlusion = false;
    check(decideFor(camera, settings, boxAt(0.0f, 64.0f, 20.0f), 0.0f, false, false, world) == Decision::Draw,
          "occlusion culling is off by default");
    settings.occlusion = true;

    const Slab lowWall{10, 11, 64};
    const World lowWorld = slabWorld(lowWall);
    check(decideFor(camera, settings, boxAt(0.0f, 64.0f, 20.0f), 0.0f, false, false, lowWorld) == Decision::Draw,
          "a head poking over a low wall stays visible");

    check(decideFor(camera, settings, boxAt(0.0f, 64.0f, 20.0f), 0.0f, false, true, world) == Decision::Draw,
          "another player behind a wall is drawn by default");
    settings.cullPlayers = true;
    check(decideFor(camera, settings, boxAt(0.0f, 64.0f, 20.0f), 0.0f, false, true, world) == Decision::CullOccluded,
          "the player exemption can be switched off for occlusion too");
    settings.cullPlayers = false;

    check(decideFor(camera, settings, boxAt(0.0f, 64.0f, 20.0f), 0.0f, false, false, world, 0) == Decision::Draw,
          "an exhausted ray budget draws instead of stalling");

    settings.occlusionMinDistance = 40.0f;
    check(decideFor(camera, settings, boxAt(0.0f, 64.0f, 20.0f), 0.0f, false, false, world) == Decision::Draw,
          "occlusion is not tested below its minimum distance");
    settings.occlusionMinDistance = 8.0f;

    // The actor's own volume never occludes it, even when the world reports
    // its voxels as solid (a mob pushed into a block, sand falling on it).
    const Slab ownVolume{20, 21, 1000};
    const World ownWorld = slabWorld(ownVolume);
    check(decideFor(camera, settings, boxAt(0.3f, 64.0f, 20.3f), 0.0f, false, false, ownWorld) == Decision::Draw,
          "the actor's own voxels are never treated as a wall");
}

void testRayTraversal() {
    std::printf("rayBlocked\n");
    const Slab wall{10, 11, 1000};
    const World world = slabWorld(wall);
    RayBudget budget{4096};

    check(rayBlocked(world, Vec3{0.5f, 64.5f, 0.5f}, Vec3{0.5f, 64.5f, 20.5f}, nullptr, 160, budget),
          "a ray through a wall is blocked");
    check(!rayBlocked(world, Vec3{0.5f, 64.5f, 0.5f}, Vec3{0.5f, 64.5f, 5.5f}, nullptr, 160, budget),
          "a ray that stops before the wall is clear");
    check(!rayBlocked(world, Vec3{0.5f, 64.5f, 0.5f}, Vec3{0.5f, 64.5f, 20.5f}, nullptr, 3, budget),
          "running out of steps answers visible");
    check(!rayBlocked(world, Vec3{0.5f, 64.5f, 10.5f}, Vec3{0.5f, 64.5f, 20.5f}, nullptr, 160, budget),
          "the camera's own voxel is never tested");
    check(!rayBlocked(World{}, Vec3{0.5f, 64.5f, 0.5f}, Vec3{0.5f, 64.5f, 20.5f}, nullptr, 160, budget),
          "an empty world blocks nothing");
    check(!rayBlocked(world, Vec3{NAN, 64.5f, 0.5f}, Vec3{0.5f, 64.5f, 20.5f}, nullptr, 160, budget),
          "a non-finite origin answers visible");

    RayBudget counted{4096};
    rayBlocked(world, Vec3{0.5f, 64.5f, 0.5f}, Vec3{0.5f, 64.5f, 20.5f}, nullptr, 160, counted);
    check(counted.remaining < 4096, "every voxel lookup spends budget");

    check(!boxOccluded(World{}, Vec3{0.5f, 64.5f, 0.5f}, boxAt(0.5f, 64.0f, 20.0f), 160, budget),
          "boxOccluded without a world is false");
    check(boxOccluded(world, Vec3{0.5f, 64.5f, 0.5f}, boxAt(0.5f, 64.0f, 20.0f), 160, budget),
          "boxOccluded sees the wall");
    RayBudget tiny{2};
    check(!boxOccluded(world, Vec3{0.5f, 64.5f, 0.5f}, boxAt(0.5f, 64.0f, 20.0f), 160, tiny),
          "boxOccluded stops when the budget runs out");
}

} // namespace

int main() {
    testLookDirection();
    testFrustumAngles();
    testBoxValidation();
    testFrustum();
    testDistance();
    testOcclusion();
    testRayTraversal();

    std::printf("\n%s\n", g_failures == 0 ? "all sodium cull checks passed" : "sodium cull checks FAILED");
    return g_failures == 0 ? 0 : 1;
}
