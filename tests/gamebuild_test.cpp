// Unit tests for the game-build gate and the safe-memory guards.
// Build and run via ./scripts/run_tests.sh.
//
// Every offset and vtable index this SDK ships was read out of one Minecraft
// build. Two things keep a different build (the 1.26.66 crash report) from
// taking the game down when a container screen opens:
//
//   * parseGameBuild / containerAbiTrustedFor decide whether the layout may
//     be used at all, and
//   * safemem::isGameCode refuses to call an address that is not executable
//     game code, whatever a vtable slot happens to contain.
//
// These are the pure parts of both, exercised on the host.

#include <bedrocktools/sdk/GameBuild.hpp>
#include <bedrocktools/sdk/SafeMemory.hpp>

#include <cstdio>
#include <cstdlib>
#include <string>

namespace {

int g_failures = 0;

void check(bool condition, const char* what) {
    if (condition) std::printf("  ok   %s\n", what);
    else { std::printf("  FAIL %s\n", what); ++g_failures; }
}

using bedrocktools::sdk::GameBuild;
using bedrocktools::sdk::containerAbiTrustedFor;
using bedrocktools::sdk::parseGameBuild;

void testVersionParsing() {
    std::printf("version parsing\n");

    const GameBuild four = parseGameBuild("1.26.66.2");
    check(four.known, "a full four-part version is understood");
    check(four.major == 1 && four.minor == 26 && four.patch == 66 && four.revision == 2,
          "1.26.66.2 parses into its four components");

    const GameBuild three = parseGameBuild("1.26.60");
    check(three.known && three.patch == 60 && three.revision == 0,
          "a three-part version leaves the revision at zero");

    check(parseGameBuild("v1.26.60.4").patch == 60, "a leading 'v' is ignored");
    const GameBuild latest = parseGameBuild("v1.26.70.1 (Android)");
    check(latest.known && latest.major == 1 && latest.minor == 26 &&
              latest.patch == 70 && latest.revision == 1,
          "the upstream 1.26.70 build string parses with its revision and suffix");
    check(parseGameBuild("1.26.66.2 (Android)").patch == 66, "a trailing suffix is ignored");
    check(parseGameBuild("Minecraft 1.26.66.2").patch == 66, "a leading word is ignored");

    check(!parseGameBuild("").known, "an empty string is not a build");
    check(!parseGameBuild("unknown").known, "a non-numeric string is not a build");
    check(!parseGameBuild("26").known, "a single number is not a build");
    check(!parseGameBuild("99999999.1").known, "an absurd component is rejected");

    // The hook has not run yet: no version, and therefore no verified layout.
    check(!containerAbiTrustedFor(GameBuild{}), "an unknown build is never trusted");
}

void testTrustedBuilds() {
    std::printf("verified builds\n");

    check(containerAbiTrustedFor(parseGameBuild("1.26.60.4")),
          "the build the offsets were derived from is trusted");
    check(containerAbiTrustedFor(parseGameBuild("1.26.60.5")),
          "a hotfix revision of that build is trusted too");
    check(!containerAbiTrustedFor(parseGameBuild("1.26.66.2")),
          "1.26.66 is NOT trusted (its layout was never read)");
    check(!containerAbiTrustedFor(parseGameBuild("1.26.70.1")),
          "1.26.70 signature support does not imply verified container ABI");
    check(!containerAbiTrustedFor(parseGameBuild("1.26.50.4")),
          "an older patch line is not trusted either");
    check(!containerAbiTrustedFor(parseGameBuild("1.27.60.1")),
          "a different minor version is not trusted");
    check(!containerAbiTrustedFor(parseGameBuild("2.26.60.1")),
          "a different major version is not trusted");
}

void testCodeAddressGuard() {
    std::printf("code address guard\n");
    namespace mem = bedrocktools::sdk::safemem;

    check(!mem::isGameCode(nullptr), "a null pointer is not callable");
    check(!mem::isGameCode(reinterpret_cast<const void*>(0x1ULL)),
          "a tiny integer is not callable");
    check(!mem::isGameCode(reinterpret_cast<const void*>(0xDEADBEEFDEADULL)),
          "an unmapped address is not callable");

    int onStack = 0;
    check(!mem::isGameCode(&onStack), "a stack address is not callable");
    static int inData = 0;
    check(!mem::isGameCode(&inData), "a data address is not callable");
    check(mem::isGameCode(reinterpret_cast<const void*>(&testCodeAddressGuard)),
          "a real function address is callable");

    // The strict case: when the game library is mapped, only its own
    // executable pages count. This fixture stands in for that map.
    mem::CodeMap map;
    map.loaded = true;
    map.hasGameLibrary = true;
    map.count = 2;
    map.ranges[0] = mem::CodeRange{0x1000, 0x2000, true};
    map.ranges[1] = mem::CodeRange{0x8000, 0x9000, false};
    check(mem::codeMapContains(map, reinterpret_cast<const void*>(0x1500ULL)),
          "an address inside the game library is callable");
    check(!mem::codeMapContains(map, reinterpret_cast<const void*>(0x8500ULL)),
          "an executable page of another library is refused");
    check(!mem::codeMapContains(map, reinterpret_cast<const void*>(0x2000ULL)),
          "the end of a range is exclusive");
    check(!mem::codeMapContains(map, reinterpret_cast<const void*>(0x4000ULL)),
          "an address between mappings is refused");

    // ARM64 top-byte-ignore: a tagged pointer is the same address.
    const auto tagged = reinterpret_cast<const void*>(0x4200000000001500ULL);
    check(mem::codeMapContains(map, tagged), "a tagged pointer resolves to its address");
}

void testSafeReads() {
    std::printf("safe reads\n");
    namespace mem = bedrocktools::sdk::safemem;

    struct Sample {
        std::uint64_t first = 0x1122334455667788ULL;
        std::uint32_t second = 0xAABBCCDDu;
    } sample;

    std::uint64_t first = 0;
    check(mem::read(&sample, 0, first) && first == sample.first, "a valid read returns the value");
    std::uint32_t second = 0;
    check(mem::read(&sample, offsetof(Sample, second), second) && second == sample.second,
          "an offset read returns the member");

    std::uint64_t ignored = 0;
    check(!mem::read(reinterpret_cast<const void*>(0x4ULL), 0, ignored),
          "a bogus pointer fails instead of faulting");
    check(!mem::read(reinterpret_cast<const void*>(0xDEADBEEFDEADULL), 0, ignored),
          "an unmapped pointer fails instead of faulting");
    check(!mem::readBytes(nullptr, &ignored, sizeof(ignored)), "a null source fails");

    // The libc++ std::string the game owns, in both of its layouts.
    alignas(8) std::uint8_t shortString[24]{};
    const std::string shortText = "minecraft:chest";
    shortString[0] = static_cast<std::uint8_t>(shortText.size() << 1);
    std::memcpy(shortString + 1, shortText.data(), shortText.size());
    std::string decoded;
    check(mem::readStdString(shortString, decoded) && decoded == shortText,
          "an inline (SSO) game string decodes");

    const std::string longText(40, 'a');
    alignas(8) std::uint8_t longString[24]{};
    const std::uint64_t capacity = (longText.size() + 1) | 1ULL;
    const std::uint64_t size = longText.size();
    const auto pointer = reinterpret_cast<std::uint64_t>(longText.data());
    std::memcpy(longString, &capacity, sizeof(capacity));
    std::memcpy(longString + 8, &size, sizeof(size));
    std::memcpy(longString + 16, &pointer, sizeof(pointer));
    check(mem::readStdString(longString, decoded) && decoded == longText,
          "an out-of-line game string decodes");

    // A garbage "string" must not produce a name the module would act on.
    alignas(8) std::uint8_t garbage[24]{};
    garbage[0] = 0xFFu; // long form, absurd length, bogus pointer
    check(!mem::readStdString(garbage, decoded), "a garbage string is rejected");

    alignas(8) std::uint8_t binary[24]{};
    binary[0] = 4 << 1;
    binary[1] = 0x01;
    check(!mem::readStdString(binary, decoded), "non-printable bytes are rejected");

    check(!mem::readStdString(shortString, decoded, 4),
          "a name longer than the caller's limit is rejected");
}

} // namespace

int main() {
    testVersionParsing();
    testTrustedBuilds();
    testCodeAddressGuard();
    testSafeReads();

    if (g_failures != 0) {
        std::printf("\n%d check(s) failed\n", g_failures);
        return 1;
    }
    std::printf("\nall game build + safe memory checks passed\n");
    return 0;
}
