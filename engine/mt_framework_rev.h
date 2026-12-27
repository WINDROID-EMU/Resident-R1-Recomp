// Reverse-engineered MT Framework (Resident Evil: Revelations 3DS, TID 000400000009ff00)
// Verified addresses, offsets, and function entry points from code.bin and 3dsrecomp/generated/rev/.
#pragma once
#include <stdint.h>

namespace rev_engine {

// ---- Global Singletons ----
constexpr uint32_t kPtrGameMode      = 0x00afac18u; // sMain* (sMain + 0x18 -> +0x20 == 1 for Raid/Coop)
constexpr uint32_t kPtrCoopManager   = 0x00afacf8u; // sCoopManager*
constexpr uint32_t kPtrItemBox       = 0x00afad10u; // sItemBox* (Campaign)
constexpr uint32_t kPtrItemBoxCoop   = 0x00afad14u; // sItemBoxCoop* (Raid Mode)
constexpr uint32_t kPtrUnitManager   = 0x00afae10u; // sUnit*
constexpr uint32_t kPtrPlayer        = 0x00afae68u; // uPlayer*
constexpr uint32_t kPtrSaveData      = 0x00afae30u; // sSaveData*

// ---- Class / Unit IDs (via f_0082f91c) ----
constexpr uint32_t kClassMask        = 0xf00f0000u;
constexpr uint32_t kClassEnemy       = 0x80010000u;
constexpr uint32_t kClassWeapon      = 0x80050000u;

// ---- Graphics & Rendering Functions / Offsets ----
// nMath::MakePerspectiveMatrix(mat44* out, float near, float far, float fovy_rad, float aspect)
// Called by camera projection setup (f_0021fb2c) and others; s2 = fovy_rad.
constexpr uint32_t kFnMakePerspectiveMatrix = 0x0079c324u;

// Fog state setter (called from cFog::update at 0x0077d218 reading cFog + 0x92 = mFogEnable)
// r0 = render_ctx, r1 = pass, r2 = bool enable
constexpr uint32_t kFnSetFogEnable          = 0x0075b35cu;

// sMain (0x00afac18) graphics member offsets (verified in f_003f2fd4 / code_0003f.c)
constexpr uint32_t kSMainGameFilters        = 0x30u; // mGameFilters
constexpr uint32_t kSMainGameLights         = 0x34u; // mGameLights
constexpr uint32_t kSMainEffectColorCorrect = 0x38u; // mEffectColorCorrect

// cFog (code_00077.c:15457, 16135)
constexpr uint32_t kCFogEnable              = 0x92u; // u8 mFogEnable

// sRender / LOD (code_00078.c:20243)
constexpr uint32_t kRenderDefaultLODType    = 0x12cu; // u32 mDefaultLODType

// ---- Gameplay / Unit Offsets ----
// uPlayer (0x00afae68)
constexpr uint32_t kPlayerLifePoint         = 0xd88u; // s32 mLifePoint (synced to +0x1720 via f_005b9518)
constexpr uint32_t kPlayerItemPack          = 0xe28u; // cItemPack*
constexpr uint32_t kPlayerOxygen            = 0xe5cu; // float mOxygen
constexpr uint32_t kPlayerMaxOxygen         = 0xe70u; // float mMaxOxygen
constexpr uint32_t kFnPlayerSetLife         = 0x005b9518u;

// cItemPack (uPlayer + 0xe28, code_0004f.c:6765, 10099)
constexpr uint32_t kItemPackBulletSlots     = 0x40u; // 12 x u32 reserve ammo
constexpr uint32_t kItemPackSubWeaponSlots  = 0xa0u; // 5 x u32 grenades
constexpr uint32_t kItemPackHerbNum         = 0xc8u; // s32 mHerbNum
constexpr uint32_t kItemPackCurSlot         = 0xd0u; // u32 equipped slot index (vtable[0x18] -> uWeapon*)

// uWeapon
constexpr uint32_t kWeaponMagAmmo           = 0xdc4u; // s32 current magazine
constexpr uint32_t kFnWeaponGetMaxMag       = 0x005f6efcu;

// uEnemy (sUnit list, class 0x80010000)
constexpr uint32_t kEnemyLifePoint          = 0x1118u; // s32 mLifePoint
constexpr uint32_t kEnemyMaxLifePoint       = 0x1120u; // s32 mMaxLifePoint
constexpr uint32_t kEnemyGenesisYield       = 0xe48u;  // float mGenesisAnalyzeDataQuantity
constexpr uint32_t kFnUnitGetId             = 0x0082f91cu;
constexpr uint32_t kFnUnitIsDead            = 0x0084e0e4u;

// sCoopManager (0x00afacf8)
constexpr uint32_t kCoopMaxHpBase           = 0x68u;
constexpr uint32_t kCoopMaxHpBonus          = 0x70u;
constexpr uint32_t kCoopBattlePoints        = 0x80u; // u32 Raid Mode BP

// sItemBox (0x00afad10 / 0x00afad14)
constexpr uint32_t kItemBoxSlotCount        = 0x1cu;
constexpr uint32_t kItemBoxSlotArray        = 0x28u;
constexpr uint32_t kFnGetKeyManager         = 0x009aef54u;

}  // namespace rev_engine
