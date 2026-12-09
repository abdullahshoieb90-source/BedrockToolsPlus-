#include "core/Runtime.hpp"
#include <pl/Mod.hpp>

#ifdef BEDROCKTOOLS_TRAJECTORY_ONLY
class TrajectoryPreviewMod {
public:
    static TrajectoryPreviewMod& instance() {
        static TrajectoryPreviewMod mod;
        return mod;
    }

    bool load(pl::mod::ModContext& context) { return bedrocktools::core::Runtime::get().load(context); }
    bool enable(pl::mod::ModContext& context) { return bedrocktools::core::Runtime::get().enable(context); }
    bool disable(pl::mod::ModContext& context) { return bedrocktools::core::Runtime::get().disable(context); }
    bool unload(pl::mod::ModContext& context) { return bedrocktools::core::Runtime::get().unload(context); }
};

PL_REGISTER_MOD(TrajectoryPreviewMod, TrajectoryPreviewMod::instance())
#elif defined(BEDROCKTOOLS_ITEMHIGHLIGHTER_ONLY)
class ItemHighlighterMod {
public:
    static ItemHighlighterMod& instance() {
        static ItemHighlighterMod mod;
        return mod;
    }

    bool load(pl::mod::ModContext& context) { return bedrocktools::core::Runtime::get().load(context); }
    bool enable(pl::mod::ModContext& context) { return bedrocktools::core::Runtime::get().enable(context); }
    bool disable(pl::mod::ModContext& context) { return bedrocktools::core::Runtime::get().disable(context); }
    bool unload(pl::mod::ModContext& context) { return bedrocktools::core::Runtime::get().unload(context); }
};

PL_REGISTER_MOD(ItemHighlighterMod, ItemHighlighterMod::instance())
#elif defined(BEDROCKTOOLS_BETTERF3_ONLY)
class BetterF3Mod {
public:
    static BetterF3Mod& instance() {
        static BetterF3Mod mod;
        return mod;
    }

    bool load(pl::mod::ModContext& context) { return bedrocktools::core::Runtime::get().load(context); }
    bool enable(pl::mod::ModContext& context) { return bedrocktools::core::Runtime::get().enable(context); }
    bool disable(pl::mod::ModContext& context) { return bedrocktools::core::Runtime::get().disable(context); }
    bool unload(pl::mod::ModContext& context) { return bedrocktools::core::Runtime::get().unload(context); }
};

PL_REGISTER_MOD(BetterF3Mod, BetterF3Mod::instance())
#elif defined(BEDROCKTOOLS_IMMERSIVEPORTALS_ONLY)
class ImmersivePortalsMod {
public:
    static ImmersivePortalsMod& instance() {
        static ImmersivePortalsMod mod;
        return mod;
    }

    bool load(pl::mod::ModContext& context) { return bedrocktools::core::Runtime::get().load(context); }
    bool enable(pl::mod::ModContext& context) { return bedrocktools::core::Runtime::get().enable(context); }
    bool disable(pl::mod::ModContext& context) { return bedrocktools::core::Runtime::get().disable(context); }
    bool unload(pl::mod::ModContext& context) { return bedrocktools::core::Runtime::get().unload(context); }
};

PL_REGISTER_MOD(ImmersivePortalsMod, ImmersivePortalsMod::instance())
#elif defined(BEDROCKTOOLS_AUTOARMOR_ONLY)
class AutoArmorMod {
public:
    static AutoArmorMod& instance() {
        static AutoArmorMod mod;
        return mod;
    }

    bool load(pl::mod::ModContext& context) { return bedrocktools::core::Runtime::get().load(context); }
    bool enable(pl::mod::ModContext& context) { return bedrocktools::core::Runtime::get().enable(context); }
    bool disable(pl::mod::ModContext& context) { return bedrocktools::core::Runtime::get().disable(context); }
    bool unload(pl::mod::ModContext& context) { return bedrocktools::core::Runtime::get().unload(context); }
};

PL_REGISTER_MOD(AutoArmorMod, AutoArmorMod::instance())
#elif defined(BEDROCKTOOLS_CHESTSTEALER_ONLY)
class ChestStealerMod {
public:
    static ChestStealerMod& instance() {
        static ChestStealerMod mod;
        return mod;
    }

    bool load(pl::mod::ModContext& context) { return bedrocktools::core::Runtime::get().load(context); }
    bool enable(pl::mod::ModContext& context) { return bedrocktools::core::Runtime::get().enable(context); }
    bool disable(pl::mod::ModContext& context) { return bedrocktools::core::Runtime::get().disable(context); }
    bool unload(pl::mod::ModContext& context) { return bedrocktools::core::Runtime::get().unload(context); }
};

PL_REGISTER_MOD(ChestStealerMod, ChestStealerMod::instance())
#elif defined(BEDROCKTOOLS_AIMASSIST_ONLY)
class AimAssistMod {
public:
    static AimAssistMod& instance() {
        static AimAssistMod mod;
        return mod;
    }

    bool load(pl::mod::ModContext& context) { return bedrocktools::core::Runtime::get().load(context); }
    bool enable(pl::mod::ModContext& context) { return bedrocktools::core::Runtime::get().enable(context); }
    bool disable(pl::mod::ModContext& context) { return bedrocktools::core::Runtime::get().disable(context); }
    bool unload(pl::mod::ModContext& context) { return bedrocktools::core::Runtime::get().unload(context); }
};

PL_REGISTER_MOD(AimAssistMod, AimAssistMod::instance())
#elif defined(BEDROCKTOOLS_AUTOBOW_ONLY)
class AutoBowMod {
public:
    static AutoBowMod& instance() {
        static AutoBowMod mod;
        return mod;
    }

    bool load(pl::mod::ModContext& context) { return bedrocktools::core::Runtime::get().load(context); }
    bool enable(pl::mod::ModContext& context) { return bedrocktools::core::Runtime::get().enable(context); }
    bool disable(pl::mod::ModContext& context) { return bedrocktools::core::Runtime::get().disable(context); }
    bool unload(pl::mod::ModContext& context) { return bedrocktools::core::Runtime::get().unload(context); }
};

PL_REGISTER_MOD(AutoBowMod, AutoBowMod::instance())
#elif defined(BEDROCKTOOLS_SODIUM_ONLY)
class SodiumMod {
public:
    static SodiumMod& instance() {
        static SodiumMod mod;
        return mod;
    }

    bool load(pl::mod::ModContext& context) { return bedrocktools::core::Runtime::get().load(context); }
    bool enable(pl::mod::ModContext& context) { return bedrocktools::core::Runtime::get().enable(context); }
    bool disable(pl::mod::ModContext& context) { return bedrocktools::core::Runtime::get().disable(context); }
    bool unload(pl::mod::ModContext& context) { return bedrocktools::core::Runtime::get().unload(context); }
};

PL_REGISTER_MOD(SodiumMod, SodiumMod::instance())
#else
class BedrockToolsPlusMod {
public:
    static BedrockToolsPlusMod& instance() {
        static BedrockToolsPlusMod mod;
        return mod;
    }

    bool load(pl::mod::ModContext& context) { return bedrocktools::core::Runtime::get().load(context); }
    bool enable(pl::mod::ModContext& context) { return bedrocktools::core::Runtime::get().enable(context); }
    bool disable(pl::mod::ModContext& context) { return bedrocktools::core::Runtime::get().disable(context); }
    bool unload(pl::mod::ModContext& context) { return bedrocktools::core::Runtime::get().unload(context); }
};

PL_REGISTER_MOD(BedrockToolsPlusMod, BedrockToolsPlusMod::instance())
#endif
