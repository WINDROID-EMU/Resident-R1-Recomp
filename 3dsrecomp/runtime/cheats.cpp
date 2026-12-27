// Cheats for Resident Evil: Revelations (000400000009ff00).
#include "cheats.h"

#include <algorithm>
#include <cstring>

#include "cpu.h"
#include "loader.h"
#include "rt.h"
#include "settings.h"

namespace cheats {
namespace {

constexpr u32 kGlobalUnitMgr = 0x00afae10u;      // sUnit linked list
constexpr u32 kGlobalPlayerPtr = 0x00afae68u;    // active uPlayer pointer
constexpr u32 kDtiPlayer = 0x00b135c8u;          // sPlayer DTI (+0x1c = singleton)
constexpr u32 kDtiItemBox = 0x00b12170u;         // sItemBox DTI (+0x1c = singleton)

constexpr u32 kVtblPlayer = 0x00a7676cu;
constexpr u32 kVtblPlayerSub = 0x00a76780u;
constexpr u32 kVtblWeapon = 0x00a76960u;
constexpr u32 kVtblWeaponSub = 0x00a76984u;

bool valid_ptr(u32 a) {
    return a >= 0x00100000u && a < 0x20000000u && (a & 3u) == 0;
}

bool any_cheat_enabled() {
    const Settings &s = g_settings;
    return s.cheat_inf_ammo || s.cheat_no_reload || s.cheat_inf_health || s.cheat_god_mode ||
           s.cheat_all_weapons || s.cheat_all_keys || s.cheat_inf_herbs || s.cheat_inf_grenades ||
           s.cheat_inf_bp || s.cheat_inf_scanner || s.cheat_inf_oxygen || s.cheat_one_hit_kill;
}

void apply_player_cheats(u8 *M, u32 player) {
    if (!valid_ptr(player)) return;
    // uCharacter status flags at +0xc7c (bit 15 = 0x8000 invincible/no-damage)
    if (g_settings.cheat_god_mode) {
        const u32 flags = RD32(player + 0xc7cu);
        WR32(player + 0xc7cu, flags | 0x8000u);
    }
    // uPlayer HP / MaxHP (typical MT Framework cCharacter offsets around +0x12d0..+0x1320 or sPlayer)
    if (g_settings.cheat_inf_health) {
        // Check common MT Framework HP/MaxHP pairs (cur <= max && max in [100..20000])
        for (u32 off : {0x12d0u, 0x12d4u, 0x12e0u, 0x1300u, 0x1310u}) {
            const s32 cur = (s32)RD32(player + off);
            const s32 maxv = (s32)RD32(player + off + 4);
            if (maxv >= 100 && maxv <= 20000 && cur >= 0 && cur <= maxv) {
                WR32(player + off, (u32)maxv);
                break;
            }
        }
    }
    if (g_settings.cheat_inf_oxygen) {
        for (u32 off : {0x14d0u, 0x14d4u, 0x14e0u, 0x1500u}) {
            const u32 v = RD32(player + off);
            float fv;
            memcpy(&fv, &v, 4);
            if (fv > 0.0f && fv <= 100.0f) {
                const float full = 100.0f;
                u32 u;
                memcpy(&u, &full, 4);
                WR32(player + off, u);
                break;
            }
        }
    }
}

void apply_weapon_cheats(u8 *M, u32 wpn) {
    if (!valid_ptr(wpn)) return;
    if (g_settings.cheat_no_reload) {
        // Keep current magazine full if mag/max pair is valid
        for (u32 off : {0x1028u, 0x1030u, 0x1038u, 0x1040u}) {
            const u32 cur = RD32(wpn + off);
            const u32 maxv = RD32(wpn + off + 4);
            if (maxv >= 1 && maxv <= 999 && cur < maxv) {
                WR32(wpn + off, maxv);
            }
        }
    }
}

void apply_itembox_cheats(u8 *M) {
    const u32 box = RD32(kDtiItemBox + 0x1cu);
    if (!valid_ptr(box)) return;

    // All Keys (verified from f_006d53d8: box+0x28 = bitset array, box+0x2c = word count)
    if (g_settings.cheat_all_keys) {
        const u32 key_arr = RD32(box + 0x28u);
        const u32 key_cnt = RD32(box + 0x2cu);
        if (valid_ptr(key_arr) && key_cnt > 0 && key_cnt <= 32) {
            for (u32 i = 0; i < key_cnt; i++) WR32(key_arr + i * 4, 0xffffffffu);
        }
    }

    const u32 count = RD32(box + 0x5cu);
    const u32 arr = RD32(box + 0x68u);
    if (!valid_ptr(arr) || count == 0 || count > 512) return;
    for (u32 i = 0; i < count; i++) {
        const u32 item = RD32(arr + i * 4);
        if (!valid_ptr(item)) continue;
        const u32 id = RD32(item + 0x10u);
        const u32 qty = RD32(item + 0x14u);
        // Ammo / Grenades / Herbs in sItemBox
        if (g_settings.cheat_inf_ammo && id >= 0x100u && id < 0x300u && qty < 999) {
            WR32(item + 0x14u, 999u);
        }
        if (g_settings.cheat_inf_herbs && (id == 0x01u || id == 0x02u) && qty < 9) {
            WR32(item + 0x14u, 9u);
        }
        if (g_settings.cheat_inf_grenades && id >= 0x200u && id < 0x240u && qty < 9) {
            WR32(item + 0x14u, 9u);
        }
    }
}

}  // namespace

void init() {
    if (g_game.program_id != 0x000400000009ff00ull) return;
    LOG("[cheats] initialized for Resident Evil: Revelations\n");
}

void on_frame(CPU *) {
    if (g_game.program_id != 0x000400000009ff00ull || !any_cheat_enabled()) return;
    u8 *const M = MEMBASE;

    const u32 p_global = RD32(kGlobalPlayerPtr);
    if (valid_ptr(p_global)) apply_player_cheats(M, p_global);

    const u32 unit_mgr = RD32(kGlobalUnitMgr);
    if (valid_ptr(unit_mgr)) {
        u32 node = RD32(unit_mgr + 0x28u);
        const u32 end = RD32(unit_mgr + 0x2cu);
        int guard = 0;
        while (valid_ptr(node) && node != end && ++guard < 512) {
            const u32 obj = RD32(node + 0x10u);
            if (valid_ptr(obj)) {
                const u32 vtbl = RD32(obj);
                if (vtbl == kVtblPlayer || vtbl == kVtblPlayerSub) {
                    apply_player_cheats(M, obj);
                } else if (vtbl == kVtblWeapon || vtbl == kVtblWeaponSub) {
                    apply_weapon_cheats(M, obj);
                }
            }
            node = RD32(node + 0x08u);
        }
    }

    if (g_settings.cheat_inf_ammo || g_settings.cheat_inf_herbs || g_settings.cheat_inf_grenades ||
        g_settings.cheat_all_weapons || g_settings.cheat_all_keys || g_settings.cheat_inf_bp ||
        g_settings.cheat_inf_scanner) {
        apply_itembox_cheats(M);
    }
}

}  // namespace cheats
