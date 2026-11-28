#pragma once
//
// Host-side stand-in for the preloader's <pl/Mod.hpp>.
//
// Only the declarations the mod's own headers name are provided: the tests that
// include this fake stub core::Runtime out themselves, so the mod context is
// never actually used - it only has to exist for src/core/Runtime.hpp to
// compile without the Android preloader SDK installed.
//
// Host tests only - never include this from product code.

namespace pl::mod {

struct ModContext;

} // namespace pl::mod
