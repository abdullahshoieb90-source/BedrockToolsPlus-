#pragma once

#include <bedrocktools/memory/Signatures.hpp>
#include <bedrocktools/sdk/GameBuild.hpp>
#include <bedrocktools/sdk/Memory.hpp>
#include <bedrocktools/sdk/Offsets.hpp>

namespace bedrocktools::sdk {

class BlockSource {
public:
    int dimensionId() {
        using Function = int (*)(BlockSource*);
        const auto address = memory::resolve(memory::SignatureId::BlockSourceGetDimensionId);
        if (address) return reinterpret_cast<Function>(address)(this);
        return containerAbiTrusted()
            ? virtualCall<int>(this, offsets::VTable::BlockSource_getDimensionId)
            : -1;
    }
};

}
