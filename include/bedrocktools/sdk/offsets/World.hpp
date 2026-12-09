#pragma once

#include <cstddef>
#include <cstdint>

namespace bedrocktools::sdk::offsets {

namespace Player {
inline constexpr std::size_t mName = 0xB40;
inline constexpr std::size_t mSkin = 0xA30;
// Player-owned GameMode pointer on the supported 1.26.60 client (verified from
// Player::getGameMode @ 0x1020A1F8, Player::setPlayerGameType @ 0x101ED5F4,
// and Player::~Player @ 0x101EE1C0). Older positions are kept as candidates for
// minor game patches; readers must validate the pointed-to object before use.
inline constexpr std::size_t mGameMode = 0xA08;
inline constexpr std::size_t mGameModeLegacy = 0xAC8;
inline constexpr std::size_t mGameModeAlt = 0xAB8;
}

namespace GameMode {
// Back-pointer to the owning Player (verified from GameMode::useItem @ 0x100A0CEC).
inline constexpr std::size_t mPlayer = 0x8;
}

namespace Mob {
inline constexpr std::size_t mHealthAttribute = 0x1A0;
}

namespace AttributeInstance {
inline constexpr std::size_t mCurrentValue = 0x8;
}

namespace Actor {
inline constexpr std::size_t mEntityContext = 0x8;
inline constexpr std::size_t mEntityData = 0x140;
inline constexpr std::size_t mStateVectorComponent = 0x230;
inline constexpr std::size_t mActorRotationComponent = 0x240;
inline constexpr std::size_t mLevel = 0x1F0;
inline constexpr std::size_t mDimension = 0x1E0;
inline constexpr std::size_t mHurtTime = 0x1B4;
inline constexpr std::size_t mCategories = 0x228;
inline constexpr std::size_t mRemoved = 0x269;
inline constexpr std::size_t mNameTagHash = 0x1A0;
inline constexpr std::size_t mFilteredNameTag = 0x2F0;
}

// The component pointed to by Actor::mStateVectorComponent. Its first member
// is the actor's current world position and its second member is the
// position from the previous tick; together they drive partial-tick
// interpolation (pos = prev + (cur - prev) * partialTicks).
namespace StateVectorComponent {
inline constexpr std::size_t mPosition = 0x0;
inline constexpr std::size_t mPreviousPosition = 0xC;
}

// Bitmask values for the actor category flags stored in Actor::mCategories,
// in the order of the ActorCategory enum of the 1.21+ decompile. The Hitbox
// module relies on IsMob (1 << 1) being the "mob" bit.
namespace ActorCategories {
inline constexpr std::uint32_t IsPlayer             = 1u << 0;
inline constexpr std::uint32_t IsMob                = 1u << 1;
inline constexpr std::uint32_t IsItem               = 1u << 2;
inline constexpr std::uint32_t IsProjectile         = 1u << 3;
inline constexpr std::uint32_t IsFireball           = 1u << 4;
inline constexpr std::uint32_t IsHangingObject      = 1u << 5;
inline constexpr std::uint32_t IsWaterCreature      = 1u << 6;
inline constexpr std::uint32_t IsMonster            = 1u << 7;
inline constexpr std::uint32_t IsCreature           = 1u << 8;
inline constexpr std::uint32_t IsWaterMob           = 1u << 9;
inline constexpr std::uint32_t IsAmbient            = 1u << 10;
inline constexpr std::uint32_t IsFlying             = 1u << 11;
inline constexpr std::uint32_t IsPowderSnowCreature = 1u << 12;
inline constexpr std::uint32_t IsMinecart           = 1u << 13;
inline constexpr std::uint32_t IsVehicle            = 1u << 14;
inline constexpr std::uint32_t IsTNT                = 1u << 15;
}

namespace ActorDataIds {
// Health is data id 1 in the synced actor data (the same numbering the wire
// protocol uses since 1.16.100: HEALTH = 1, FUSE_LENGTH = 55,
// ALWAYS_SHOW_NAMETAG = 81). It is an int on vanilla-style servers and a
// float on others, so readers must accept both DataItem types.
inline constexpr std::size_t Health = 1;
inline constexpr std::size_t FuseTime = 55;
inline constexpr std::size_t NametagAlwaysShow = 81;
}

namespace ActorFlags {
inline constexpr int CanShowName = 14;
inline constexpr int AlwaysShowName = 15;
}

namespace DataItem {
inline constexpr std::size_t mType = 0x8;
inline constexpr std::size_t mId = 0xA;
// Matches the upstream 26.70 SDK; Plus has no local consumer that verifies
// this payload offset against a game binary.
inline constexpr std::size_t mValue = 0xC;
inline constexpr std::size_t mMinimumSize = 0x18;
inline constexpr std::uint8_t ByteType = 0;
inline constexpr std::uint8_t ShortType = 1;
inline constexpr std::uint8_t IntType = 2;
inline constexpr std::uint8_t FloatType = 3;
}

namespace BuiltInActorComponents {
inline constexpr std::size_t mAABBShapeComponent = 8;
}

namespace AABBShapeComponent {
inline constexpr std::size_t mAABB = 0;
}

namespace Level {
inline constexpr std::size_t mActorManager = 0x470;
inline constexpr std::size_t mHitResultWrapper = 0x1C8;
inline constexpr std::size_t mPortalForcer = 0x180;
}

namespace PortalForcer {
inline constexpr std::size_t mLevel = 0x28;
inline constexpr std::size_t mDimListHead = 0xA40;
inline constexpr std::size_t mDimCount = 0xA48;
inline constexpr std::size_t DimNodeNext = 0x00;
inline constexpr std::size_t DimNodeDimId = 0x10;
inline constexpr std::size_t DimNodeRecordHead = 0x28;
inline constexpr std::size_t DimNodeRecordCount = 0x30;
inline constexpr std::size_t RecordNext = 0x00;
inline constexpr std::size_t RecordTpX = 0x10;
inline constexpr std::size_t RecordTpY = 0x14;
inline constexpr std::size_t RecordTpZ = 0x18;
// Bedrock serializes Span, Xa, Za via CompoundTag::getByte (signed 8-bit fields
// packed sequentially right after BlockPos mTpPos).
inline constexpr std::size_t RecordByte0 = 0x1C;
inline constexpr std::size_t RecordByte1 = 0x1D;
inline constexpr std::size_t RecordByte2 = 0x1E;
}

namespace GameMode {
inline constexpr std::size_t mDestroyProgress = 0x24;
}

namespace UniqueOwnerPointer {
// UniqueOwnerPointer stores its reference-control owner first and the owned
// value second. Both members are pointer-sized on the supported arm64 ABI.
inline constexpr std::size_t mValue = sizeof(std::uintptr_t);
}

namespace HitResult {
inline constexpr std::size_t mStartPos = 0;
inline constexpr std::size_t mRayDir = 12;
inline constexpr std::size_t mType = 24;
inline constexpr std::size_t mFacing = 28;
inline constexpr std::size_t mBlockPos = 32;
inline constexpr std::size_t mPos = 44;
// The actor the entity hit refers to. Readers must never dereference this
// blindly: use it only for equality comparison against actor pointers from a
// trusted actor fetch (the layout after mPos is not pinned by a signature).
inline constexpr std::size_t mEntity = 56;
inline constexpr int TypeBlock = 0;
inline constexpr int TypeEntity = 1;
inline constexpr int TypeEntityOutOfRange = 2;
inline constexpr int TypeNoHit = 3;
}

namespace HitResultWrapper {
inline constexpr std::size_t mHitResult = 0;
}

namespace Dimension {
inline constexpr std::size_t mLevel = 0xA0;
inline constexpr std::size_t mBlockSource = 208;
// Verified from OverworldDimension/NetherDimension/TheEndDimension vtable[4]
// (getDimensionId @ 0x10B3F808: ldr w0, [x0, #0x170]; ret).
inline constexpr std::size_t mId = 0x170;
inline constexpr std::size_t mWeather = 0x1B8;
}

namespace Biome {
inline constexpr std::size_t mHash = 400;
}

namespace Weather {
inline constexpr std::size_t mOldRainLevel = 0x34;
inline constexpr std::size_t mRainLevel = 0x38;
inline constexpr std::size_t mTargetRainLevel = 0x3C;
inline constexpr std::size_t mOldLightningLevel = 0x40;
inline constexpr std::size_t mLightningLevel = 0x44;
inline constexpr std::size_t mTargetLightningLevel = 0x48;
}

}
