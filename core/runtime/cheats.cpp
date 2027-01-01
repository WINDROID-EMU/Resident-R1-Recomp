// Verified cheats and FOV override for Resident Evil: Revelations (000400000009ff00).
#include "cheats.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "cpu.h"
#include "rt.h"
#include "settings.h"

namespace {

constexpr u32 kGameModePtr = 0x00afac18u;
constexpr u32 kCoopMgrPtr = 0x00afacf8u;
constexpr u32 kItemBoxPtr = 0x00afad10u;
constexpr u32 kItemBoxCoopPtr = 0x00afad14u;
constexpr u32 kUnitMgrPtr = 0x00afae10u;
constexpr u32 kPlayerPtr = 0x00afae68u;

constexpr u32 kFnPlayerSetLife = 0x005b9518u;
constexpr u32 kFnWeaponGetMaxMag = 0x005f6efcu;
constexpr u32 kFnUnitGetId = 0x0082f91cu;
constexpr u32 kFnUnitIsDead = 0x0084e0e4u;
constexpr u32 kFnGetKeyMgr = 0x009aef54u;

constexpr u32 kClassMask = 0xf00f0000u;
constexpr u32 kClassEnemy = 0x80010000u;

inline bool valid_ptr(u32 a) {
    return a >= mem::HEAP_BASE && a < 0x20000000u && (a & 3u) == 0;
}

inline bool valid_code_ptr(u32 a) {
    return a >= mem::CODE_BASE && a < 0x00b00000u && (a & 3u) == 0;
}

inline float r_f32(u32 a) {
    float f = 0.0f;
    u32 v = r32(a);
    memcpy(&f, &v, 4);
    return f;
}

inline void w_f32(u32 a, float f) {
    u32 v = 0;
    memcpy(&v, &f, 4);
    w32(a, v);
}

bool is_coop_mode() {
    u32 m = r32(kGameModePtr);
    if (!valid_ptr(m)) return false;
    u32 p = r32(m + 0x18u);
    return valid_ptr(p) && r8(p + 0x20u) == 1;
}

u32 get_player() {
    u32 p = r32(kPlayerPtr);
    return valid_ptr(p) ? p : 0;
}

s32 get_max_hp() {
    u32 coop = r32(kCoopMgrPtr);
    if (!valid_ptr(coop)) return 1000;
    s32 max_hp = (s32)r32(coop + 0x68u) + (s32)r32(coop + 0x70u) + 1;
    return (max_hp >= 100 && max_hp <= 99999) ? max_hp : 1000;
}

void apply_player_cheats(CPU *c, u32 player) {
    // Health & God Mode (uPlayer + 0xd88 = mLifePoint, updated via 0x005b9518 with shadow + 0x1720)
    if (g_settings.cheat_inf_health || g_settings.cheat_god_mode) {
        s32 max_hp = get_max_hp();
        s32 cur_hp = (s32)r32(player + 0xd88u);
        if (cur_hp >= 0 && cur_hp < max_hp) {
            rt_guest_call(c, kFnPlayerSetLife, player, (u32)max_hp);
        }
    }

    // Infinite Oxygen (uPlayer + 0xe5c = mOxygen, + 0xe70 = mMaxOxygen)
    if (g_settings.cheat_inf_oxygen) {
        float max_o2 = r_f32(player + 0xe70u);
        float cur_o2 = r_f32(player + 0xe5cu);
        if (std::isfinite(max_o2) && max_o2 > 0.0f && max_o2 <= 10000.0f &&
            (!std::isfinite(cur_o2) || cur_o2 < max_o2)) {
            w_f32(player + 0xe5cu, max_o2);
        }
    }

    // cItemPack* at uPlayer + 0xe28
    u32 pack = r32(player + 0xe28u);
    if (!valid_ptr(pack)) return;

    // Infinite Reserve Ammo (cItemPack + 0x40..+0x6f, 12 u32 slots)
    if (g_settings.cheat_inf_ammo) {
        for (u32 i = 0; i < 12; ++i) {
            u32 addr = pack + 0x40u + i * 4u;
            u32 cur = r32(addr);
            if (cur > 0 && cur < 999u) w32(addr, 999u);
        }
    }

    // Infinite Grenades (cItemPack + 0xa0..+0xb3, 5 u32 slots)
    if (g_settings.cheat_inf_grenades) {
        for (u32 i = 0; i < 5; ++i) {
            u32 addr = pack + 0xa0u + i * 4u;
            u32 cur = r32(addr);
            if (cur > 0 && cur < 99u) w32(addr, 99u);
        }
    }

    // Infinite Herbs (cItemPack + 0xc8 = mHerbNum)
    if (g_settings.cheat_inf_herbs) {
        if ((s32)r32(pack + 0xc8u) < 5) w32(pack + 0xc8u, 5u);
    }

    // No Reload (equipped uWeapon* via cItemPack::vtable[0x18], magazine at uWeapon + 0xdc4)
    if (g_settings.cheat_no_reload) {
        u32 vtbl = r32(pack);
        u32 slot = r32(pack + 0xd0u);
        if (valid_code_ptr(vtbl) && slot < 8u) {
            u32 get_wpn = r32(vtbl + 0x18u);
            if (valid_code_ptr(get_wpn)) {
                u32 wpn = rt_guest_call(c, get_wpn, pack, slot);
                if (valid_ptr(wpn)) {
                    u32 max_mag = rt_guest_call(c, kFnWeaponGetMaxMag, wpn);
                    if (max_mag > 0 && max_mag <= 999u && r32(wpn + 0xdc4u) < max_mag) {
                        w32(wpn + 0xdc4u, max_mag);
                    }
                }
            }
        }
    }
}

void apply_unit_cheats(CPU *c, u32 player) {
    if (!g_settings.cheat_one_hit_kill && !g_settings.cheat_inf_scanner) return;
    u32 su = r32(kUnitMgrPtr);
    if (!valid_ptr(su)) return;

    u32 end = r32(su + 0x2cu);
    u32 node = r32(su + 0x28u);
    int guard = 0;
    while (valid_ptr(node) && node != end && guard++ < 512) {
        u32 unit = r32(node + 0x10u);
        if (valid_ptr(unit) && unit != player) {
            u32 id = rt_guest_call(c, kFnUnitGetId, unit);
            if ((id & kClassMask) == kClassEnemy && rt_guest_call(c, kFnUnitIsDead, unit) == 0) {
                if (g_settings.cheat_one_hit_kill) {
                    s32 hp = (s32)r32(unit + 0x1118u);
                    if (hp > 1 && hp < 10000000) {
                        w32(unit + 0x1118u, 1u);
                    }
                }
                if (g_settings.cheat_inf_scanner) {
                    // Instant 100% scan yield on enemies (mGenesisAnalyzeDataQuantity at +0xe48)
                    float q = r_f32(unit + 0xe48u);
                    if (std::isfinite(q) && q >= 0.0f && q < 100.0f) {
                        w_f32(unit + 0xe48u, 100.0f);
                    }
                }
            }
        }
        node = r32(node + 0x8u);
    }
}

void apply_global_cheats(CPU *c) {
    // Infinite BP (Raid Mode: sCoopManager + 0x80)
    if (g_settings.cheat_inf_bp) {
        u32 coop = r32(kCoopMgrPtr);
        if (valid_ptr(coop) && r32(coop + 0x80u) < 9999999u) {
            w32(coop + 0x80u, 9999999u);
        }
    }

    // All Keys (key bitset verified in f_006d53d8)
    if (g_settings.cheat_all_keys) {
        u32 mgr = rt_guest_call(c, kFnGetKeyMgr, 0u);
        if (valid_ptr(mgr)) {
            u32 cnt = r32(mgr + 0x2cu);
            u32 arr = r32(mgr + 0x28u);
            if (cnt > 0 && cnt <= 64u && valid_ptr(arr)) {
                u32 first = r32(arr);
                // Guard against mistaking a pointer array for a bitset
                if (!valid_ptr(first)) {
                    for (u32 i = 0; i < cnt; ++i) w32(arr + i * 4u, 0xFFFFFFFFu);
                }
            }
        }
    }

    // All Weapons: top up existing sItemBox weapon slots' ammo/level if unlocked
    if (g_settings.cheat_all_weapons) {
        u32 box = r32(is_coop_mode() ? kItemBoxCoopPtr : kItemBoxPtr);
        if (valid_ptr(box)) {
            u32 cnt = r32(box + 0x1cu);
            u32 arr = r32(box + 0x28u);
            if (cnt > 0 && cnt <= 256u && valid_ptr(arr)) {
                for (u32 i = 0; i < cnt; ++i) {
                    u32 wpn = r32(arr + i * 4u);
                    if (valid_ptr(wpn) && r32(wpn + 0x4u) != 0x80000000u) {
                        // Unlock weapon slot usability flag
                        u32 flg = r32(wpn + 0x8u);
                        if ((flg & 1u) == 0) w32(wpn + 0x8u, flg | 1u);
                    }
                }
            }
        }
    }
}

}  // namespace

extern "C" void cheats_on_perspective(CPU *c) {
    if (!c || g_settings.fov <= 0) return;
    // Apply FOV only when a player exists in-game (not title screen / menus).
    if (!get_player()) return;

    // Verified gameplay camera LRs from live device logcat:
    // - 0x0078c590, 0x007df258: normal third-person / aiming gameplay camera (tail-calls)
    // - 0x0021fb84, 0x0066ef8c: door / attack / event camera
    const u32 lr = c->r[14];
    if (lr != 0x0078c590u && lr != 0x007df258u && lr != 0x0021fb84u && lr != 0x0066ef8cu) return;

    constexpr float kDegToRad = 3.14159265358979323846f / 180.0f;
    constexpr float kDefaultRad = 40.0f * kDegToRad;
    constexpr float kMaxRad = 178.0f * kDegToRad;

    const float in_rad = c->s[2];
    if (!std::isfinite(in_rad) || in_rad <= 0.0f) return;

    const float target_rad = float(g_settings.fov) * kDegToRad;
    float fovy;
    if (in_rad <= kDefaultRad) {
        // Scale proportionally when aiming/zooming in
        fovy = in_rad * (float(g_settings.fov) / 40.0f);
    } else {
        // During hit reactions/stagger, add the delta instead of multiplying it
        fovy = target_rad + (in_rad - kDefaultRad);
    }
    c->s[2] = std::clamp(fovy, 0.01f, kMaxRad);
}

extern "C" void cheats_on_fog(CPU *c) {
    if (c && !g_settings.gfx_fog) c->r[2] = 0;
}

namespace cheats {

void init() {}

void on_frame(CPU *c) {
    if (!c) return;
    u32 player = get_player();
    if (player) apply_player_cheats(c, player);
    apply_unit_cheats(c, player);
    apply_global_cheats(c);
}

}  // namespace cheats
