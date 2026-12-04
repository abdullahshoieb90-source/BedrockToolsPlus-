// Host test for the Sodium module's particle thinning
// (src/modules/performance/sodium_particles.hpp).
//
// The selection is pure: it reads a list of particles and copies the entries
// that are kept, so it is tested without game memory or hooks.
//
// Build: g++ -std=c++20 -Wall -Wextra -O1 -I src -I include
//        tests/sodium_particles_test.cpp -o /tmp/sodium_particles_test
// Run:   /tmp/sodium_particles_test

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <vector>

#include "modules/performance/sodium_particles.hpp"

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

// A list of n legacy entries; entry i belongs to particle 0x100000 + i * 0x40
// and is filled with a recognisable pattern.
struct LegacyList {
    std::unique_ptr<std::uint8_t[]> bytes;
    std::size_t count = 0;

    explicit LegacyList(std::size_t n) : bytes(new std::uint8_t[n * sodium::kLegacyEntrySize]()), count(n) {
        for (std::size_t i = 0; i < n; ++i) {
            std::uint8_t* entry = bytes.get() + i * sodium::kLegacyEntrySize;
            const std::uint64_t particle = 0x100000 + i * 0x40;
            std::memcpy(entry, &particle, sizeof(particle));
            std::memset(entry + 8, static_cast<int>(i & 0xFF), sodium::kLegacyEntrySize - 8);
        }
    }

    const void* begin() const { return bytes.get(); }
    const void* end() const { return bytes.get() + count * sodium::kLegacyEntrySize; }
    std::uint64_t particle(std::size_t i) const {
        std::uint64_t value = 0;
        std::memcpy(&value, bytes.get() + i * sodium::kLegacyEntrySize, sizeof(value));
        return value;
    }
};

} // namespace

int main() {
    std::printf("keepParticle\n");
    check(sodium::keepParticle(1, 100) && sodium::keepParticle(0x1234567890, 100), "100 percent keeps everything");
    check(!sodium::keepParticle(1, 0) && !sodium::keepParticle(0x1234567890, 0), "0 percent keeps nothing");
    check(!sodium::keepParticle(1, -5), "a negative density keeps nothing");
    check(sodium::keepParticle(1, 250), "a density above 100 keeps everything");
    {
        int kept = 0;
        for (std::uint64_t id = 1; id <= 10000; ++id) kept += sodium::keepParticle(id * 0x40, 50) ? 1 : 0;
        check(kept > 4700 && kept < 5300, "50 percent keeps about half of the particles");
        kept = 0;
        for (std::uint64_t id = 1; id <= 10000; ++id) kept += sodium::keepParticle(id * 0x40, 25) ? 1 : 0;
        check(kept > 2300 && kept < 2700, "25 percent keeps about a quarter");
    }
    {
        bool monotone = true;
        for (std::uint64_t id = 1; id <= 2000; ++id) {
            if (sodium::keepParticle(id, 25) && !sodium::keepParticle(id, 50)) monotone = false;
        }
        check(monotone, "a particle kept at a lower density is kept at a higher one");
    }

    std::printf("legacy engine\n");
    {
        LegacyList list(400);
        std::vector<std::uint8_t> out(400 * sodium::kLegacyEntrySize);
        const sodium::Selection all = sodium::selectLegacyParticles(list.begin(), list.end(), 100, out.data());
        check(all.usable && all.kept == 400, "100 percent copies every entry");

        const sodium::Selection half = sodium::selectLegacyParticles(list.begin(), list.end(), 50, out.data());
        check(half.usable && half.kept > 150 && half.kept < 250, "50 percent copies about half of the entries");

        // The copied entries are exactly the kept entries of the original
        // list: whole, unmodified and in the original order.
        bool intact = true;
        std::size_t next = 0;
        for (std::size_t i = 0; i < list.count && intact; ++i) {
            if (!sodium::keepParticle(list.particle(i), 50)) continue;
            const std::uint8_t* source = list.bytes.get() + i * sodium::kLegacyEntrySize;
            if (next == half.kept) intact = false;
            if (std::memcmp(out.data() + next * sodium::kLegacyEntrySize, source, sodium::kLegacyEntrySize) != 0) {
                intact = false;
            }
            ++next;
        }
        check(intact && next == half.kept, "the copied entries are whole and in the original order");

        std::vector<std::uint8_t> again(400 * sodium::kLegacyEntrySize);
        const sodium::Selection repeat = sodium::selectLegacyParticles(list.begin(), list.end(), 50, again.data());
        check(repeat.kept == half.kept &&
                  std::memcmp(again.data(), out.data(), half.kept * sodium::kLegacyEntrySize) == 0,
              "the same list yields the same particles every frame");

        const sodium::Selection none = sodium::selectLegacyParticles(list.begin(), list.end(), 0, out.data());
        check(none.usable && none.kept == 0, "0 percent copies nothing");
    }
    {
        LegacyList list(8);
        std::vector<std::uint8_t> out(8 * sodium::kLegacyEntrySize);
        check(!sodium::selectLegacyParticles(nullptr, list.end(), 50, out.data()).usable, "a null list is not usable");
        check(!sodium::selectLegacyParticles(list.begin(), nullptr, 50, out.data()).usable, "a null end is not usable");
        check(!sodium::selectLegacyParticles(reinterpret_cast<const void*>(0x100), list.end(), 50, out.data()).usable,
              "an implausible begin is not usable");
        check(!sodium::selectLegacyParticles(list.end(), list.begin(), 50, out.data()).usable,
              "a reversed list is not usable");
        const auto* begin = static_cast<const std::uint8_t*>(list.begin());
        check(!sodium::selectLegacyParticles(begin, begin + 3 * sodium::kLegacyEntrySize + 8, 50, out.data()).usable,
              "a list that is not a whole number of entries is not usable");
        check(!sodium::selectLegacyParticles(begin + 4, begin + 4 + sodium::kLegacyEntrySize, 50, out.data()).usable,
              "a misaligned list is not usable");
        check(!sodium::selectLegacyParticles(begin, begin, 50, out.data()).usable, "an empty list is not usable");
        const sodium::Selection one = sodium::selectLegacyParticles(begin, begin + sodium::kLegacyEntrySize, 50,
                                                                    out.data());
        check(one.usable && one.kept <= 1, "a one-entry list is usable");
    }

    std::printf("particle system\n");
    {
        std::vector<std::uint64_t> indices(400);
        for (std::size_t i = 0; i < indices.size(); ++i) indices[i] = 1000 + i;
        std::vector<std::uint64_t> out(indices.size());

        const sodium::Selection all =
            sodium::selectSystemParticles(indices.data(), indices.data() + indices.size(), 100, out.data());
        check(all.usable && all.kept == 400, "100 percent copies every index");

        const sodium::Selection half =
            sodium::selectSystemParticles(indices.data(), indices.data() + indices.size(), 50, out.data());
        check(half.usable && half.kept > 150 && half.kept < 250, "50 percent copies about half of the indices");
        check(half.kept >= 1 && out[0] == indices[0], "the first index is always kept");

        bool ordered = true;
        std::size_t next = 0;
        for (std::size_t i = 0; i < indices.size() && ordered; ++i) {
            if (next < half.kept && out[next] == indices[i]) ++next;
        }
        check(ordered && next == half.kept, "the copied indices are a subsequence of the original");

        const sodium::Selection none =
            sodium::selectSystemParticles(indices.data(), indices.data() + indices.size(), 0, out.data());
        check(none.usable && none.kept == 1, "0 percent keeps only the index the pass reads first");
    }
    {
        std::vector<std::uint64_t> indices(8);
        std::vector<std::uint64_t> out(8);
        check(!sodium::selectSystemParticles(nullptr, indices.data() + 8, 50, out.data()).usable,
              "a null list is not usable");
        check(!sodium::selectSystemParticles(indices.data() + 8, indices.data(), 50, out.data()).usable,
              "a reversed list is not usable");
        const auto* bytes = reinterpret_cast<const std::uint8_t*>(indices.data());
        check(!sodium::selectSystemParticles(indices.data(), reinterpret_cast<const std::uint64_t*>(bytes + 20), 50,
                                             out.data())
                   .usable,
              "a list that is not a whole number of indices is not usable");
        check(!sodium::selectSystemParticles(reinterpret_cast<const std::uint64_t*>(bytes + 4),
                                             reinterpret_cast<const std::uint64_t*>(bytes + 12), 50, out.data())
                   .usable,
              "a misaligned list is not usable");
        check(!sodium::selectSystemParticles(indices.data(), indices.data(), 50, out.data()).usable,
              "an empty list is not usable");
    }

    std::printf("\n%s\n", g_failures == 0 ? "all sodium particle checks passed" : "sodium particle checks FAILED");
    return g_failures == 0 ? 0 : 1;
}
