#pragma once

// Pure culling math for the Sodium module.
//
// Nothing in here touches game memory or hooks: the module feeds it a camera,
// an actor box and a settings snapshot, and it answers "draw or skip". That
// keeps every decision host-testable (tests/sodium_cull_test.cpp) and makes
// the fail-open rules explicit: whenever an input is unusable the answer is
// always "draw".
//
// The three tests, in the order decide() applies them:
//
//   1. View frustum  - an axis-aligned box completely outside the five planes
//                      (near, left, right, top, bottom) is skipped.
//   2. Distance      - a box whose nearest point is farther than the
//                      configured limit is skipped.
//   3. Occlusion     - a box whose sample points are all hidden behind solid
//                      blocks is skipped (opt-in, costs ray traversal).
//
// The box is grown by a margin (plus the actor's per-tick displacement, since
// the mesh is drawn between the previous and the current tick position) so a
// model that sticks out of its collision box, a name tag, or a fast arrow is
// never culled because the raw box was a hair too small.

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace sodium {

inline constexpr float kPi = 3.14159265358979323846f;
inline constexpr float kDegToRad = kPi / 180.0f;

// A collision box with any side longer than this is a bad read, not an actor.
inline constexpr float kMaxBoxExtent = 64.0f;
// Upper bound for the per-tick displacement margin (blocks). A larger
// difference between the previous and the current position is a teleport, so
// the render position is the new one anyway.
inline constexpr float kMaxMotionMargin = 8.0f;
// Half-angles are capped just below 90 degrees so every plane normal stays
// well defined (tan() would blow up at exactly 90).
inline constexpr float kMaxHalfFov = 89.0f * kDegToRad;

// Field-of-view safety margins. The game's FOV can be boosted by sprinting,
// speed effects, elytra or a modified option, and the aspect ratio of a
// phone can reach ~21:9, so the frustum is built wider than the reported
// value instead of trusting it exactly.
inline constexpr float kUnknownFovDegrees = 110.0f; // the maximum FOV setting
inline constexpr float kFovScaleMargin = 1.25f;
inline constexpr float kFovDegreeMargin = 5.0f;
inline constexpr float kMaxAspect = 2.4f;

struct Vec3 {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
};

struct Box {
    Vec3 min;
    Vec3 max;
};

struct Camera {
    Vec3 position;
    Vec3 forward;                  // unit vector
    float verticalHalfFov = 0.8f;  // radians
    float horizontalHalfFov = 1.2f;
};

struct Settings {
    bool frustum = true;
    bool distance = true;
    bool occlusion = false;
    // Other players keep their distance/occlusion culling off unless this is
    // set: a player behind a wall still has a name tag that shows through it.
    bool cullPlayers = false;
    float maxDistance = 128.0f;        // blocks, camera to nearest box point
    float nearKeep = 3.0f;             // never cull anything this close
    float boxMargin = 1.25f;           // blocks added around the collision box
    float occlusionMinDistance = 8.0f; // occlusion is only tested beyond this
    int maxRaySteps = 160;             // voxels per occlusion ray
};

// Solid-block query supplied by the caller (the module passes the game's
// BlockSource::isSolidBlockingBlock). Returning false for glass, water,
// slabs or fences keeps the test conservative: only full opaque cubes hide
// an actor.
struct World {
    using SolidQuery = bool (*)(const void* context, int x, int y, int z);
    const void* context = nullptr;
    SolidQuery isSolid = nullptr;
    explicit operator bool() const { return isSolid != nullptr; }
};

// Voxel lookups left for the current frame. When it runs out the occlusion
// test answers "visible", so a crowded frame degrades to plain frustum and
// distance culling instead of stalling.
struct RayBudget {
    int remaining = 0;
};

enum class Decision : std::uint8_t {
    Draw,
    CullFrustum,
    CullDistance,
    CullOccluded,
};

inline bool isFinite(const Vec3& v) {
    return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}

inline Vec3 add(const Vec3& a, const Vec3& b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
inline Vec3 sub(const Vec3& a, const Vec3& b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
inline float dot(const Vec3& a, const Vec3& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline float length(const Vec3& v) { return std::sqrt(dot(v, v)); }

inline bool validBox(const Box& box) {
    if (!isFinite(box.min) || !isFinite(box.max)) return false;
    const float dx = box.max.x - box.min.x;
    const float dy = box.max.y - box.min.y;
    const float dz = box.max.z - box.min.z;
    if (dx < 0.0f || dy < 0.0f || dz < 0.0f) return false;
    return dx <= kMaxBoxExtent && dy <= kMaxBoxExtent && dz <= kMaxBoxExtent;
}

inline Box expandBox(const Box& box, float margin) {
    const float m = margin > 0.0f ? margin : 0.0f;
    return Box{{box.min.x - m, box.min.y - m, box.min.z - m},
               {box.max.x + m, box.max.y + m, box.max.z + m}};
}

// Distance from a point to a box (0 when the point is inside it).
inline float pointBoxDistance(const Vec3& p, const Box& box) {
    const float dx = std::fmax(box.min.x - p.x, std::fmax(p.x - box.max.x, 0.0f));
    const float dy = std::fmax(box.min.y - p.y, std::fmax(p.y - box.max.y, 0.0f));
    const float dz = std::fmax(box.min.z - p.z, std::fmax(p.z - box.max.z, 0.0f));
    return std::sqrt(dx * dx + dy * dy + dz * dz);
}

// Bedrock view vector for a rotation in degrees (Vec2.x = pitch, Vec2.y =
// yaw). Same convention the Hitbox overlay uses.
inline Vec3 lookDirection(float yawDegrees, float pitchDegrees) {
    const float yaw = yawDegrees * kDegToRad;
    const float pitch = pitchDegrees * kDegToRad;
    const float cosPitch = std::cos(pitch);
    return Vec3{-std::sin(yaw) * cosPitch, -std::sin(pitch), std::cos(yaw) * cosPitch};
}

// Options::getPlayerViewPerspective(): 0 = first person, 1 = third person
// back, 2 = third person front. The front view looks at the player's face,
// so the view vector is the look vector reversed.
inline Vec3 perspectiveForward(const Vec3& look, int perspective) {
    if (perspective == 2) return Vec3{-look.x, -look.y, -look.z};
    return look;
}

// The direction a camera at `position` looks in when it aims at `target`.
// This is the vector LevelRenderer::renderLevel itself derives from the
// camera position and the point the camera looks at, so it is right in every
// perspective (first person, third person back and third person front) and
// does not depend on the player's rotation. Returns false when the two
// points are too close together to define a direction.
inline bool viewDirection(const Vec3& position, const Vec3& target, Vec3& out) {
    const Vec3 d = sub(target, position);
    const float len = length(d);
    if (!std::isfinite(len) || len < 1e-3f) return false;
    out = Vec3{d.x / len, d.y / len, d.z / len};
    return true;
}

// Vertical and horizontal half-angles (radians) for a reported field of view.
// An unknown or nonsensical value falls back to the widest setting so the
// frustum can only ever be too wide, never too narrow.
inline void frustumHalfAngles(float fovDegrees, float& verticalHalf, float& horizontalHalf) {
    float fov = fovDegrees;
    if (!std::isfinite(fov)) fov = kUnknownFovDegrees;
    fov = std::clamp(fov, 30.0f, 170.0f);
    const float half = 0.5f * fov * kDegToRad;
    float vertical = std::atan(std::tan(half) * kFovScaleMargin) + kFovDegreeMargin * kDegToRad;
    vertical = std::clamp(vertical, 20.0f * kDegToRad, kMaxHalfFov);
    const float horizontal = std::min(std::atan(std::tan(vertical) * kMaxAspect), kMaxHalfFov);
    verticalHalf = vertical;
    horizontalHalf = horizontal;
}

// Camera-space axes for a forward vector. right = forward x worldUp,
// up = right x forward. Looking straight up or down leaves "right" undefined
// (the cross product vanishes); any horizontal axis is then equally valid
// because the frustum is symmetric around the vertical.
inline void frustumBasis(const Vec3& forward, Vec3& right, Vec3& up) {
    float rx = -forward.z;
    float rz = forward.x;
    float len = std::sqrt(rx * rx + rz * rz);
    if (len < 1e-4f) {
        rx = -1.0f;
        rz = 0.0f;
        len = 1.0f;
    }
    right = Vec3{rx / len, 0.0f, rz / len};
    up = Vec3{right.y * forward.z - right.z * forward.y,
              right.z * forward.x - right.x * forward.z,
              right.x * forward.y - right.y * forward.x};
}

// True when the whole box is outside at least one frustum plane. Each plane
// is tested against the box corner that lies farthest along the plane's
// inward normal (the "p-vertex"), which is exact for axis-aligned boxes: the
// box is outside a plane only when even that most-inside corner is outside.
// A box that merely pokes through a plane is kept, so nothing that could be
// on screen is ever culled.
inline bool outsideFrustum(const Camera& camera, const Box& box) {
    if (!isFinite(camera.position) || !isFinite(camera.forward)) return false;
    Vec3 right;
    Vec3 up;
    frustumBasis(camera.forward, right, up);

    const float vHalf = std::clamp(camera.verticalHalfFov, 0.05f, kMaxHalfFov);
    const float hHalf = std::clamp(camera.horizontalHalfFov, 0.05f, kMaxHalfFov);
    const float sv = std::sin(vHalf);
    const float cv = std::cos(vHalf);
    const float sh = std::sin(hHalf);
    const float ch = std::cos(hHalf);

    const Vec3 f = camera.forward;
    const Vec3 planes[5] = {
        f,                                                            // near
        Vec3{f.x * sh - right.x * ch, f.y * sh - right.y * ch, f.z * sh - right.z * ch}, // right
        Vec3{f.x * sh + right.x * ch, f.y * sh + right.y * ch, f.z * sh + right.z * ch}, // left
        Vec3{f.x * sv - up.x * cv, f.y * sv - up.y * cv, f.z * sv - up.z * cv},          // top
        Vec3{f.x * sv + up.x * cv, f.y * sv + up.y * cv, f.z * sv + up.z * cv},          // bottom
    };

    for (const Vec3& n : planes) {
        const Vec3 vertex{n.x >= 0.0f ? box.max.x : box.min.x,
                          n.y >= 0.0f ? box.max.y : box.min.y,
                          n.z >= 0.0f ? box.max.z : box.min.z};
        if (dot(n, sub(vertex, camera.position)) < 0.0f) return true;
    }
    return false;
}

inline bool voxelIntersectsBox(int x, int y, int z, const Box& box) {
    constexpr float epsilon = 1e-4f;
    const float fx = static_cast<float>(x);
    const float fy = static_cast<float>(y);
    const float fz = static_cast<float>(z);
    return fx + 1.0f > box.min.x + epsilon && fx < box.max.x - epsilon &&
           fy + 1.0f > box.min.y + epsilon && fy < box.max.y - epsilon &&
           fz + 1.0f > box.min.z + epsilon && fz < box.max.z - epsilon;
}

// Amanatides & Woo voxel traversal from origin to target. Returns true as
// soon as a solid blocking block is crossed. The camera's own voxel, the
// target's voxel and any voxel overlapping `ignore` (the actor's own box) are
// never tested, so a camera clipping into geometry or a mob hugging a wall
// cannot occlude itself. Running out of steps or budget answers "not
// blocked", i.e. visible.
inline bool rayBlocked(const World& world,
                       const Vec3& origin,
                       const Vec3& target,
                       const Box* ignore,
                       int maxSteps,
                       RayBudget& budget) {
    if (!world) return false;
    if (!isFinite(origin) || !isFinite(target)) return false;

    const float dx = target.x - origin.x;
    const float dy = target.y - origin.y;
    const float dz = target.z - origin.z;
    const float dist = std::sqrt(dx * dx + dy * dy + dz * dz);
    if (!(dist > 1e-3f)) return false;

    int x = static_cast<int>(std::floor(origin.x));
    int y = static_cast<int>(std::floor(origin.y));
    int z = static_cast<int>(std::floor(origin.z));
    const int ex = static_cast<int>(std::floor(target.x));
    const int ey = static_cast<int>(std::floor(target.y));
    const int ez = static_cast<int>(std::floor(target.z));
    if (x == ex && y == ey && z == ez) return false;

    constexpr float kInf = 1e30f;
    int stepX = 0;
    int stepY = 0;
    int stepZ = 0;
    float tMaxX = kInf;
    float tMaxY = kInf;
    float tMaxZ = kInf;
    float tDeltaX = kInf;
    float tDeltaY = kInf;
    float tDeltaZ = kInf;
    if (dx > 0.0f) {
        stepX = 1;
        tDeltaX = 1.0f / dx;
        tMaxX = (static_cast<float>(x) + 1.0f - origin.x) * tDeltaX;
    } else if (dx < 0.0f) {
        stepX = -1;
        tDeltaX = -1.0f / dx;
        tMaxX = (origin.x - static_cast<float>(x)) * tDeltaX;
    }
    if (dy > 0.0f) {
        stepY = 1;
        tDeltaY = 1.0f / dy;
        tMaxY = (static_cast<float>(y) + 1.0f - origin.y) * tDeltaY;
    } else if (dy < 0.0f) {
        stepY = -1;
        tDeltaY = -1.0f / dy;
        tMaxY = (origin.y - static_cast<float>(y)) * tDeltaY;
    }
    if (dz > 0.0f) {
        stepZ = 1;
        tDeltaZ = 1.0f / dz;
        tMaxZ = (static_cast<float>(z) + 1.0f - origin.z) * tDeltaZ;
    } else if (dz < 0.0f) {
        stepZ = -1;
        tDeltaZ = -1.0f / dz;
        tMaxZ = (origin.z - static_cast<float>(z)) * tDeltaZ;
    }

    for (int step = 0; step < maxSteps; ++step) {
        if (tMaxX < tMaxY && tMaxX < tMaxZ) {
            x += stepX;
            if (tMaxX > dist) break;
            tMaxX += tDeltaX;
        } else if (tMaxY < tMaxZ) {
            y += stepY;
            if (tMaxY > dist) break;
            tMaxY += tDeltaY;
        } else {
            z += stepZ;
            if (tMaxZ > dist) break;
            tMaxZ += tDeltaZ;
        }

        if (x == ex && y == ey && z == ez) break;
        if (ignore && voxelIntersectsBox(x, y, z, *ignore)) continue;
        if (budget.remaining <= 0) return false;
        --budget.remaining;
        if (world.isSolid(world.context, x, y, z)) return true;
    }
    return false;
}

// True when every sample point of the box is hidden behind solid blocks.
// The centre is tested first (an actor in plain view is decided by one ray),
// then the eight corners and the six face centres, so a head poking over a
// wall, a body seen through a window and a mob standing in a doorway all
// stay visible.
inline bool boxOccluded(const World& world,
                        const Vec3& eye,
                        const Box& box,
                        int maxSteps,
                        RayBudget& budget) {
    if (!world) return false;

    constexpr float kInset = 0.05f;
    Vec3 lo{box.min.x + kInset, box.min.y + kInset, box.min.z + kInset};
    Vec3 hi{box.max.x - kInset, box.max.y - kInset, box.max.z - kInset};
    if (hi.x < lo.x) lo.x = hi.x = (box.min.x + box.max.x) * 0.5f;
    if (hi.y < lo.y) lo.y = hi.y = (box.min.y + box.max.y) * 0.5f;
    if (hi.z < lo.z) lo.z = hi.z = (box.min.z + box.max.z) * 0.5f;
    const Vec3 mid{(lo.x + hi.x) * 0.5f, (lo.y + hi.y) * 0.5f, (lo.z + hi.z) * 0.5f};

    const Vec3 samples[15] = {
        mid,
        {lo.x, lo.y, lo.z}, {hi.x, lo.y, lo.z}, {lo.x, hi.y, lo.z}, {hi.x, hi.y, lo.z},
        {lo.x, lo.y, hi.z}, {hi.x, lo.y, hi.z}, {lo.x, hi.y, hi.z}, {hi.x, hi.y, hi.z},
        {mid.x, lo.y, mid.z}, {mid.x, hi.y, mid.z},
        {lo.x, mid.y, mid.z}, {hi.x, mid.y, mid.z},
        {mid.x, mid.y, lo.z}, {mid.x, mid.y, hi.z},
    };
    for (const Vec3& sample : samples) {
        if (!rayBlocked(world, eye, sample, &box, maxSteps, budget)) return false;
    }
    return true;
}

// The whole decision for one actor.
//
//   rawBox         the actor's collision box
//   motionMargin   |current - previous| tick position, in blocks
//   isLocalPlayer  never culled
//   isPlayer       another player (see Settings::cullPlayers)
//
// Anything unusable - a non-finite or absurd box, a camera that is not a
// unit vector - answers Draw.
inline Decision decide(const Camera& camera,
                       const Settings& settings,
                       const World& world,
                       const Box& rawBox,
                       float motionMargin,
                       bool isLocalPlayer,
                       bool isPlayer,
                       RayBudget& budget) {
    if (isLocalPlayer) return Decision::Draw;
    if (!validBox(rawBox)) return Decision::Draw;
    if (!isFinite(camera.position) || !isFinite(camera.forward)) return Decision::Draw;
    const float forwardLength = length(camera.forward);
    if (!(forwardLength > 0.5f && forwardLength < 1.5f)) return Decision::Draw;

    float motion = motionMargin;
    if (!std::isfinite(motion) || motion < 0.0f) return Decision::Draw;
    motion = std::min(motion, kMaxMotionMargin);

    const Box box = expandBox(rawBox, settings.boxMargin + motion);
    const float distance = pointBoxDistance(camera.position, box);

    // Close to the camera the actor can fill the screen or be attached to the
    // player (a held item, a passenger, a leash knot): always draw it.
    if (distance <= settings.nearKeep) return Decision::Draw;

    if (settings.frustum && outsideFrustum(camera, box)) return Decision::CullFrustum;

    const bool playerExempt = isPlayer && !settings.cullPlayers;
    if (settings.distance && !playerExempt && distance > settings.maxDistance) {
        return Decision::CullDistance;
    }

    if (settings.occlusion && !playerExempt && world && distance >= settings.occlusionMinDistance &&
        boxOccluded(world, camera.position, rawBox, settings.maxRaySteps, budget)) {
        return Decision::CullOccluded;
    }

    return Decision::Draw;
}

} // namespace sodium
