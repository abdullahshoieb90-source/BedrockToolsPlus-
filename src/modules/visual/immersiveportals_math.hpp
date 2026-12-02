#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <queue>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace immersiveportals {

constexpr int kDimensionOverworld = 0;
constexpr int kDimensionNether = 1;
constexpr int kDimensionEnd = 2;

// Vanilla minecraft:portal slab spans [-0.125, +0.125] along its normal axis
// inside the [-0.5, +0.5] obsidian frame. Placing the reprojected window plane
// at +0.132 puts it 7mm in front of the vanilla purple portal surface while
// remaining recessed 0.368 blocks inside the obsidian frame so the frame,
// torches, mobs, and the player's hand occlude it cleanly.
constexpr float kPortalWindowPlaneBias = 0.132f;

struct Vec3f {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;

    constexpr Vec3f operator+(const Vec3f& o) const noexcept { return {x + o.x, y + o.y, z + o.z}; }
    constexpr Vec3f operator-(const Vec3f& o) const noexcept { return {x - o.x, y - o.y, z - o.z}; }
    constexpr Vec3f operator*(float s) const noexcept { return {x * s, y * s, z * s}; }
    constexpr Vec3f operator-() const noexcept { return {-x, -y, -z}; }
};

inline constexpr float dot(const Vec3f& a, const Vec3f& b) noexcept {
    return a.x * b.x + a.y * b.y + a.z * b.z;
}

inline constexpr Vec3f cross(const Vec3f& a, const Vec3f& b) noexcept {
    return {
        a.y * b.z - a.z * b.y,
        a.z * b.x - a.x * b.z,
        a.x * b.y - a.y * b.x,
    };
}

inline constexpr float lengthSq(const Vec3f& v) noexcept {
    return dot(v, v);
}

inline float length(const Vec3f& v) noexcept {
    return std::sqrt(lengthSq(v));
}

inline Vec3f normalized(const Vec3f& v) noexcept {
    const float len = length(v);
    if (len <= 1e-6f) return {0.0f, 0.0f, 0.0f};
    const float inv = 1.0f / len;
    return {v.x * inv, v.y * inv, v.z * inv};
}

struct BlockCoord {
    int x = 0;
    int y = 0;
    int z = 0;

    constexpr bool operator==(const BlockCoord& o) const noexcept {
        return x == o.x && y == o.y && z == o.z;
    }
};

struct BlockCoordHash {
    std::size_t operator()(const BlockCoord& c) const noexcept {
        std::uint64_t h = static_cast<std::uint64_t>(static_cast<std::uint32_t>(c.x)) * 0x9E3779B97F4A7C15ULL;
        h ^= static_cast<std::uint64_t>(static_cast<std::uint32_t>(c.y)) * 0xBF58476D1CE4E5B9ULL;
        h ^= static_cast<std::uint64_t>(static_cast<std::uint32_t>(c.z)) * 0x94D049BB133111EBULL;
        return static_cast<std::size_t>(h ^ (h >> 30));
    }
};

enum class PortalAxis : std::uint8_t {
    // Aperture spans X and Y; normal points along +/-Z.
    X = 0,
    // Aperture spans Z and Y; normal points along +/-X.
    Z = 1,
};

struct PortalFrame {
    PortalAxis axis = PortalAxis::X;
    int minU = 0;
    int maxU = 0;
    int minY = 0;
    int maxY = 0;
    int planeCoord = 0;
    int blockCount = 0;

    constexpr int width() const noexcept { return maxU - minU + 1; }
    constexpr int height() const noexcept { return maxY - minY + 1; }

    constexpr float apertureMinU() const noexcept { return static_cast<float>(minU); }
    constexpr float apertureMaxU() const noexcept { return static_cast<float>(maxU + 1); }
    constexpr float apertureMinY() const noexcept { return static_cast<float>(minY); }
    constexpr float apertureMaxY() const noexcept { return static_cast<float>(maxY + 1); }
    constexpr float planeCenter() const noexcept { return static_cast<float>(planeCoord) + 0.5f; }

    constexpr float centerU() const noexcept { return 0.5f * (apertureMinU() + apertureMaxU()); }
    constexpr float centerY() const noexcept { return 0.5f * (apertureMinY() + apertureMaxY()); }
    constexpr float halfWidth() const noexcept { return 0.5f * static_cast<float>(width()); }
    constexpr float halfHeight() const noexcept { return 0.5f * static_cast<float>(height()); }

    constexpr Vec3f center() const noexcept {
        return axis == PortalAxis::X
            ? Vec3f{centerU(), centerY(), planeCenter()}
            : Vec3f{planeCenter(), centerY(), centerU()};
    }

    // Floor-aligned anchor used to match portal sills across dimensions even
    // when source and destination portals have different heights.
    constexpr Vec3f floorAnchor() const noexcept {
        return axis == PortalAxis::X
            ? Vec3f{centerU(), apertureMinY(), planeCenter()}
            : Vec3f{planeCenter(), apertureMinY(), centerU()};
    }

    constexpr Vec3f normalForSide(int side) const noexcept {
        const float s = side >= 0 ? 1.0f : -1.0f;
        return axis == PortalAxis::X ? Vec3f{0.0f, 0.0f, s} : Vec3f{s, 0.0f, 0.0f};
    }

    // Right vector u such that u x (0, 1, 0) == normalForSide(side).
    constexpr Vec3f rightForSide(int side) const noexcept {
        const Vec3f n = normalForSide(side);
        return cross(Vec3f{0.0f, 1.0f, 0.0f}, n);
    }

    // Returns +1 if camera is on the +normal side, -1 if on the -normal side,
    // or 0 if the camera is too close to the portal plane to project cleanly.
    int cameraSide(const Vec3f& cam, float minClearance = 0.025f) const noexcept {
        const float signedDist = axis == PortalAxis::X
            ? (cam.z - planeCenter())
            : (cam.x - planeCenter());
        if (signedDist > minClearance) return 1;
        if (signedDist < -minClearance) return -1;
        return 0;
    }

    // Returns the 4 aperture corners in CCW order as seen from `side` on the
    // plane shifted toward the camera by `planeBias`.
    std::array<Vec3f, 4> apertureCorners(int side, float planeBias = kPortalWindowPlaneBias) const noexcept {
        const Vec3f n = normalForSide(side);
        const Vec3f u = rightForSide(side);
        const Vec3f v{0.0f, 1.0f, 0.0f};
        const Vec3f c = center() + n * planeBias;
        const float hu = halfWidth();
        const float hv = halfHeight();
        return {{
            c - u * hu - v * hv,
            c + u * hu - v * hv,
            c + u * hu + v * hv,
            c - u * hu + v * hv,
        }};
    }

    // Checks whether a world-space point is within the portal opening column
    // (used for instant-crossing detection).
    bool containsPoint(const Vec3f& p, float margin = 0.25f) const noexcept {
        if (p.y < apertureMinY() - margin || p.y > apertureMaxY() + margin) return false;
        const float u = axis == PortalAxis::X ? p.x : p.z;
        const float w = axis == PortalAxis::X ? p.z : p.x;
        return u >= apertureMinU() - margin && u <= apertureMaxU() + margin &&
               std::fabs(w - planeCenter()) <= 0.55f + margin;
    }

    // Stable key identifying this portal frame across ticks.
    std::uint64_t stableKey() const noexcept {
        std::uint64_t k = static_cast<std::uint64_t>(axis) & 1ULL;
        k = (k * 1315423911ULL) ^ static_cast<std::uint64_t>(static_cast<std::uint32_t>(minU));
        k = (k * 1315423911ULL) ^ static_cast<std::uint64_t>(static_cast<std::uint32_t>(maxU));
        k = (k * 1315423911ULL) ^ static_cast<std::uint64_t>(static_cast<std::uint32_t>(minY));
        k = (k * 1315423911ULL) ^ static_cast<std::uint64_t>(static_cast<std::uint32_t>(maxY));
        k = (k * 1315423911ULL) ^ static_cast<std::uint64_t>(static_cast<std::uint32_t>(planeCoord));
        return k;
    }
};

// Groups contiguous minecraft:portal blocks into rectangular PortalFrames.
// `axisHint` (optional) maps a block coord to a preferred axis if a portal
// component has equal X and Z span (1xN slice).
inline std::vector<PortalFrame> detectPortalFrames(
    const std::vector<BlockCoord>& portalBlocks,
    const Vec3f& referencePos,
    std::size_t maxPortals = 6) {
    if (portalBlocks.empty()) return {};

    std::unordered_set<BlockCoord, BlockCoordHash> remaining;
    remaining.reserve(portalBlocks.size() * 2);
    for (const auto& b : portalBlocks) remaining.insert(b);

    constexpr std::array<BlockCoord, 6> kNeighbors{{
        {1, 0, 0}, {-1, 0, 0},
        {0, 1, 0}, {0, -1, 0},
        {0, 0, 1}, {0, 0, -1},
    }};

    std::vector<PortalFrame> frames;
    while (!remaining.empty()) {
        const BlockCoord seed = *remaining.begin();
        remaining.erase(remaining.begin());

        std::queue<BlockCoord> q;
        q.push(seed);
        std::vector<BlockCoord> comp;
        comp.push_back(seed);

        int minX = seed.x, maxX = seed.x;
        int minY = seed.y, maxY = seed.y;
        int minZ = seed.z, maxZ = seed.z;

        while (!q.empty()) {
            const BlockCoord cur = q.front();
            q.pop();
            for (const auto& d : kNeighbors) {
                const BlockCoord nxt{cur.x + d.x, cur.y + d.y, cur.z + d.z};
                auto it = remaining.find(nxt);
                if (it == remaining.end()) continue;
                remaining.erase(it);
                q.push(nxt);
                comp.push_back(nxt);
                minX = std::min(minX, nxt.x);
                maxX = std::max(maxX, nxt.x);
                minY = std::min(minY, nxt.y);
                maxY = std::max(maxY, nxt.y);
                minZ = std::min(minZ, nxt.z);
                maxZ = std::max(maxZ, nxt.z);
            }
        }

        // Ignore stray 1-block artifacts; a valid Nether portal is at least 2x3
        // (or 1x2 in partially loaded chunks).
        if (comp.size() < 2) continue;

        const int spanX = maxX - minX + 1;
        const int spanZ = maxZ - minZ + 1;
        PortalFrame frame{};
        frame.minY = minY;
        frame.maxY = maxY;
        frame.blockCount = static_cast<int>(comp.size());

        if (spanX >= spanZ) {
            frame.axis = PortalAxis::X;
            frame.minU = minX;
            frame.maxU = maxX;
            // Pick the Z plane with the most blocks if thick.
            if (spanZ == 1) {
                frame.planeCoord = minZ;
            } else {
                std::unordered_map<int, int> counts;
                int bestZ = minZ, bestC = -1;
                for (const auto& b : comp) {
                    const int c = ++counts[b.z];
                    if (c > bestC) {
                        bestC = c;
                        bestZ = b.z;
                    }
                }
                frame.planeCoord = bestZ;
            }
        } else {
            frame.axis = PortalAxis::Z;
            frame.minU = minZ;
            frame.maxU = maxZ;
            if (spanX == 1) {
                frame.planeCoord = minX;
            } else {
                std::unordered_map<int, int> counts;
                int bestX = minX, bestC = -1;
                for (const auto& b : comp) {
                    const int c = ++counts[b.x];
                    if (c > bestC) {
                        bestC = c;
                        bestX = b.x;
                    }
                }
                frame.planeCoord = bestX;
            }
        }

        frames.push_back(frame);
    }

    std::sort(frames.begin(), frames.end(), [&](const PortalFrame& a, const PortalFrame& b) {
        return lengthSq(a.center() - referencePos) < lengthSq(b.center() - referencePos);
    });

    if (frames.size() > maxPortals) frames.resize(maxPortals);
    return frames;
}

// Mirror of a PortalRecord extracted from PortalForcer in memory.
struct PortalForcerRecord {
    int tpX = 0;
    int tpY = 0;
    int tpZ = 0;
    int span = 2;
    int xInc = 1;
    int zInc = 0;

    PortalAxis axis() const noexcept {
        if (zInc != 0 && xInc == 0) return PortalAxis::Z;
        return PortalAxis::X;
    }
};

// Decodes Bedrock's three packed signed 8-bit PortalRecord fields (Xa, Za, Span)
// right after BlockPos mTpPos, tolerating either (xInc, zInc, span) or
// (span, xInc, zInc) field order without ever discarding a valid record.
inline void decodePortalRecordBytes(std::int8_t b0,
                                    std::int8_t b1,
                                    std::int8_t b2,
                                    PortalForcerRecord& rec) noexcept {
    auto isAxisPair = [](int a, int b) noexcept {
        return (a >= -1 && a <= 1 && b >= -1 && b <= 1) && (std::abs(a) + std::abs(b) == 1);
    };
    const int i0 = static_cast<int>(b0);
    const int i1 = static_cast<int>(b1);
    const int i2 = static_cast<int>(b2);

    if (i2 >= 2 && i2 <= 21 && isAxisPair(i0, i1)) {
        rec.xInc = i0;
        rec.zInc = i1;
        rec.span = i2;
    } else if (i0 >= 2 && i0 <= 21 && isAxisPair(i1, i2)) {
        rec.span = i0;
        rec.xInc = i1;
        rec.zInc = i2;
    } else if (i2 >= 1 && i2 <= 21 && isAxisPair(i0, i1)) {
        rec.xInc = i0;
        rec.zInc = i1;
        rec.span = i2;
    } else if (i0 >= 1 && i0 <= 21 && isAxisPair(i1, i2)) {
        rec.span = i0;
        rec.xInc = i1;
        rec.zInc = i2;
    } else {
        rec.span = 2;
        rec.xInc = 1;
        rec.zInc = 0;
    }
}

struct DestinationLink {
    int destDimension = kDimensionNether;
    PortalFrame destFrame{};
    bool linkedFromRecord = false;
    bool alignedToWorldBlocks = false;
};

inline int oppositeNetherDimension(int currentDimension) noexcept {
    if (currentDimension == kDimensionOverworld) return kDimensionNether;
    if (currentDimension == kDimensionNether) return kDimensionOverworld;
    return -1;
}

inline BlockCoord vanillaScaledPortalCoord(const PortalFrame& src, int srcDim) noexcept {
    const Vec3f anchor = src.floorAnchor();
    if (srcDim == kDimensionOverworld) {
        return {
            static_cast<int>(std::floor(anchor.x / 8.0f)),
            std::clamp(src.minY, 8, 120),
            static_cast<int>(std::floor(anchor.z / 8.0f)),
        };
    }
    return {
        static_cast<int>(std::floor(anchor.x * 8.0f)),
        std::clamp(src.minY, -56, 250),
        static_cast<int>(std::floor(anchor.z * 8.0f)),
    };
}

// Selects the closest PortalForcer record within Minecraft Bedrock's vanilla
// linking search box (16 blocks in Nether, 128 blocks in Overworld), falling
// back to exact 8:1 scaled coordinates if no record exists yet.
inline DestinationLink resolveDestinationLink(
    const PortalFrame& src,
    int srcDim,
    const std::vector<PortalForcerRecord>& destRecords) noexcept {
    DestinationLink link{};
    link.destDimension = oppositeNetherDimension(srcDim);
    if (link.destDimension < 0) return link;

    const BlockCoord scaled = vanillaScaledPortalCoord(src, srcDim);
    const int searchRadius = (link.destDimension == kDimensionNether) ? 16 : 128;

    const PortalForcerRecord* best = nullptr;
    double bestDistSq = 1e30;
    for (const auto& rec : destRecords) {
        const int dx = rec.tpX - scaled.x;
        const int dz = rec.tpZ - scaled.z;
        if (std::abs(dx) > searchRadius || std::abs(dz) > searchRadius) continue;
        const double dy = static_cast<double>(rec.tpY - scaled.y);
        const double d2 = static_cast<double>(dx) * dx + dy * dy + static_cast<double>(dz) * dz;
        if (d2 < bestDistSq) {
            bestDistSq = d2;
            best = &rec;
        }
    }

    if (best) {
        link.linkedFromRecord = true;
        link.destFrame.axis = best->axis();
        const int span = std::clamp(best->span, 1, 21);
        if (link.destFrame.axis == PortalAxis::X) {
            link.destFrame.minU = best->tpX;
            link.destFrame.maxU = best->tpX + span - 1;
            link.destFrame.planeCoord = best->tpZ;
        } else {
            link.destFrame.minU = best->tpZ;
            link.destFrame.maxU = best->tpZ + span - 1;
            link.destFrame.planeCoord = best->tpX;
        }
        link.destFrame.minY = best->tpY;
        link.destFrame.maxY = best->tpY + std::max(2, src.height() - 1);
        link.destFrame.blockCount = span * link.destFrame.height();
    } else {
        link.linkedFromRecord = false;
        link.destFrame.axis = src.axis;
        const int halfW = std::max(0, src.width() / 2);
        if (src.axis == PortalAxis::X) {
            link.destFrame.minU = scaled.x - halfW;
            link.destFrame.maxU = link.destFrame.minU + src.width() - 1;
            link.destFrame.planeCoord = scaled.z;
        } else {
            link.destFrame.minU = scaled.z - halfW;
            link.destFrame.maxU = link.destFrame.minU + src.width() - 1;
            link.destFrame.planeCoord = scaled.x;
        }
        link.destFrame.minY = scaled.y;
        link.destFrame.maxY = scaled.y + src.height() - 1;
        link.destFrame.blockCount = src.width() * src.height();
    }
    return link;
}

// Rigid-body coordinate transform mapping destination-dimension space into
// virtual source-dimension space behind `src` when viewed from `side` (+1/-1).
// Supports both parallel (X<->X, Z<->Z) and 90-degree rotated (X<->Z) portals
// with det = +1 (zero mirroring, zero distortion).
struct PortalTransform {
    Vec3f srcOrigin{};
    Vec3f dstOrigin{};
    Vec3f srcU{};
    Vec3f srcN{};
    Vec3f dstU{};
    Vec3f dstN{};

    static PortalTransform make(const PortalFrame& src, const PortalFrame& dst, int side) noexcept {
        PortalTransform t{};
        t.srcOrigin = src.floorAnchor();
        t.dstOrigin = dst.floorAnchor();
        t.srcN = src.normalForSide(side);
        t.srcU = src.rightForSide(side);
        t.dstN = dst.normalForSide(side);
        t.dstU = dst.rightForSide(side);
        return t;
    }

    Vec3f destPointToVirtualSource(const Vec3f& pDst) const noexcept {
        const Vec3f d = pDst - dstOrigin;
        const float du = dot(d, dstU);
        const float dv = d.y;
        const float dn = dot(d, dstN);
        return srcOrigin + srcU * du + Vec3f{0.0f, dv, 0.0f} + srcN * dn;
    }

    Vec3f destNormalToVirtualSource(const Vec3f& nDst) const noexcept {
        const float nu = dot(nDst, dstU);
        const float nv = nDst.y;
        const float nn = dot(nDst, dstN);
        return srcU * nu + Vec3f{0.0f, nv, 0.0f} + srcN * nn;
    }

    // Signed depth behind the destination portal plane (> 0 means behind the
    // portal in the direction the camera is looking through it).
    float depthBehindDestPortal(const Vec3f& pDst) const noexcept {
        return -dot(pDst - dstOrigin, dstN);
    }
};

struct ClipPlane {
    Vec3f point{};
    Vec3f normal{}; // Points toward the KEPT half-space.
};

struct ClippedPolygon {
    static constexpr std::size_t kMaxVerts = 12;
    std::array<Vec3f, kMaxVerts> verts{};
    std::size_t count = 0;
};

inline void clipPolygonAgainstPlane(ClippedPolygon& poly, const ClipPlane& plane) noexcept {
    if (poly.count < 3) {
        poly.count = 0;
        return;
    }

    std::array<Vec3f, ClippedPolygon::kMaxVerts> out{};
    std::size_t outCount = 0;

    auto push = [&](const Vec3f& v) noexcept {
        if (outCount < ClippedPolygon::kMaxVerts) out[outCount++] = v;
    };

    Vec3f prev = poly.verts[poly.count - 1];
    float prevDist = dot(prev - plane.point, plane.normal);
    bool prevIn = prevDist >= -1e-5f;

    for (std::size_t i = 0; i < poly.count; ++i) {
        const Vec3f cur = poly.verts[i];
        const float curDist = dot(cur - plane.point, plane.normal);
        const bool curIn = curDist >= -1e-5f;

        if (curIn != prevIn) {
            const float denom = prevDist - curDist;
            if (std::fabs(denom) > 1e-7f) {
                const float t = std::clamp(prevDist / denom, 0.0f, 1.0f);
                push(prev + (cur - prev) * t);
            }
        }
        if (curIn) push(cur);

        prev = cur;
        prevDist = curDist;
        prevIn = curIn;
    }

    poly.verts = out;
    poly.count = outCount;
}

struct PortalFrustum {
    Vec3f camera{};
    Vec3f windowCenter{};
    Vec3f windowNormal{}; // Points toward camera.
    std::array<Vec3f, 4> corners{};
    std::array<ClipPlane, 5> planes{}; // [0] = portal back-plane, [1..4] = side frustum planes.
    bool valid = false;

    static PortalFrustum build(const PortalFrame& frame,
                               const Vec3f& cam,
                               int side,
                               float planeBias = kPortalWindowPlaneBias) noexcept {
        PortalFrustum f{};
        if (side == 0) return f;

        const Vec3f n = frame.normalForSide(side);
        const Vec3f wCenter = frame.center() + n * planeBias;
        const float camToWindow = dot(cam - wCenter, n);
        // Require the camera eye to be strictly in front of the window plane
        // so ray projection never divides by zero or inverts.
        if (camToWindow <= 0.02f) return f;

        f.camera = cam;
        f.windowCenter = wCenter;
        f.windowNormal = n;
        f.corners = frame.apertureCorners(side, planeBias);

        // Plane 0: keep destination geometry on/behind the portal center plane.
        f.planes[0] = {frame.center() + n * 0.002f, -n};

        // Planes 1..4: side planes passing through camera and each aperture edge.
        for (std::size_t i = 0; i < 4; ++i) {
            const Vec3f& a = f.corners[i];
            const Vec3f& b = f.corners[(i + 1) & 3];
            Vec3f pn = cross(b - cam, a - cam);
            if (dot(wCenter - cam, pn) < 0.0f) pn = -pn;
            pn = normalized(pn);
            if (lengthSq(pn) < 0.5f) return f;
            f.planes[1 + i] = {cam, pn};
        }

        f.valid = true;
        return f;
    }

    // Clips a 3D quad against all 5 portal frustum planes.
    ClippedPolygon clipQuad(const std::array<Vec3f, 4>& quad) const noexcept {
        ClippedPolygon poly{};
        if (!valid) return poly;
        poly.count = 4;
        for (std::size_t i = 0; i < 4; ++i) poly.verts[i] = quad[i];

        for (const auto& plane : planes) {
            clipPolygonAgainstPlane(poly, plane);
            if (poly.count < 3) {
                poly.count = 0;
                return poly;
            }
        }
        return poly;
    }

    // Reprojects a clipped 3D polygon along camera view rays onto the portal
    // window plane so it renders with true 3D perspective parallax, exact
    // foreground depth occlusion, and zero bleed-through from behind-portal
    // source terrain.
    bool reprojectToWindowPlane(ClippedPolygon& poly) const noexcept {
        if (!valid || poly.count < 3) return false;
        const float numer = dot(windowCenter - camera, windowNormal); // negative
        for (std::size_t i = 0; i < poly.count; ++i) {
            const Vec3f ray = poly.verts[i] - camera;
            const float denom = dot(ray, windowNormal);
            if (denom >= -1e-5f) return false;
            const float t = numer / denom;
            if (t <= 0.0f || t > 1.05f) return false;
            poly.verts[i] = camera + ray * t;
        }
        return true;
    }
};

// Decomposes a convex polygon (3..12 vertices) into quads suitable for
// Bedrock's TessellatorBegin(mode = 1 [quads]). A triangle becomes a single
// degenerate quad (v0, v1, v2, v2); a pentagon becomes two quads, etc.
inline std::size_t quadCountForPolygon(std::size_t vertCount) noexcept {
    if (vertCount < 3) return 0;
    return (vertCount - 1) / 2;
}

template <typename EmitQuadFn>
inline void emitPolygonAsQuads(const ClippedPolygon& poly, EmitQuadFn&& emitQuad) noexcept {
    if (poly.count < 3) return;
    const Vec3f& v0 = poly.verts[0];
    std::size_t i = 1;
    while (i + 1 < poly.count) {
        const Vec3f& v1 = poly.verts[i];
        const Vec3f& v2 = poly.verts[i + 1];
        const Vec3f& v3 = (i + 2 < poly.count) ? poly.verts[i + 2] : v2;
        emitQuad(v0, v1, v2, v3);
        i += 2;
    }
}

} // namespace immersiveportals
