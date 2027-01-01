// Native minimap hook for Resident Evil: Revelations (000400000009ff00).
// uGUI_Map's constructor (0x493ddc) sets vtable 0x00a4c1e4 and inherits uGUI::draw2D (0x704b00, vtable +0x74).
#include "minimap.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <mutex>
#include <vector>

#include "cheats.h"
#include "cpu.h"
#include "loader.h"
#include "rt.h"
#include "settings.h"

namespace minimap {
namespace {

constexpr u32 kFnGuiDraw2D = 0x00704b00u;
constexpr u32 kFnCGuiDraw = 0x001f0364u;
constexpr u32 kVtblGuiMap = 0x00a4c1e4u;
constexpr u32 kVtblGuiMapBase = 0x00a4c1d0u;
constexpr u32 kGlobalScreenCfg = 0x00adf2f8u;

std::mutex g_mu;
u32 g_map_ugui = 0;
std::chrono::steady_clock::time_point g_map_last_seen{};
bool g_drawn_this_top_pass = false;
u32 g_last_top_cmd_ptr = 0;
std::vector<u32> g_bot_menu_objs;
u32 g_last_bot_cmd_ptr = 0;
bool g_drawn_menu_this_top_pass = false;
bool g_logged_capture = false;
bool g_logged_top_draw = false;
int g_trace_left = 0;
u32 g_stat_top = 0;
u32 g_stat_bot = 0;
u32 g_stat_skip_age = 0;
u32 g_stat_skip_flags = 0;

thread_local bool t_in_minimap_call = false;
thread_local bool t_drawing_map = false;

void gui_draw_hook(CPU *c) {
    if (!t_drawing_map) return;
    u8 *const M = MEMBASE;
    const u32 param = c->r[1];
    if (param >= 0x00100000u && param < 0x20000000u && (param & 3u) == 0) {
        const float op = std::clamp(g_settings.map_opacity / 100.0f, 0.1f, 1.0f);
        u32 op_u;
        memcpy(&op_u, &op, 4);
        WR32(param + 0x68u, op_u);
    }
}

bool valid_guest_ptr(u32 a) {
    return a >= 0x00100000u && a < 0x20000000u && (a & 3u) == 0;
}

bool is_map_vtbl(u32 vtbl) {
    return vtbl == kVtblGuiMap || vtbl == kVtblGuiMapBase;
}

bool is_title_menu_vtbl(u32 vtbl) {
    switch (vtbl) {
    case 0x00a49498u:  // uGUI_TitleMenu
    case 0x00a4b7e8u:  // uGUI_TitleStartRevel
    case 0x00a48c08u:  // uGUI_Continue
    case 0x00a48ec4u:  // uGUI_MenuMain
    case 0x00a48248u:  // uGUI_MenuSub
    case 0x00a49bd8u:  // uGUI_SubMenuTop
    case 0x00a49af0u:  // uGUI_SubMenuSub
    case 0x00a4b184u:  // uGUI_SubMenuSubTab
    case 0x00a492c8u:  // uGUI_SubButton
    case 0x00a49a08u:  // uGUI_SubDescWin
    case 0x00a4bf90u:  // uGUI_MessageBoxMain
    case 0x00a4bdc0u:  // uGUI_MessageBoxSub
    case 0x00a4b4bcu:  // uGUI_OptionSubRevel
    case 0x00a4a1a4u:  // uGUI_StageSelect
    case 0x00a49d00u:  // uGUI_CharaSelect
        return true;
    default:
        return false;
    }
}

void draw2d_hook(CPU *c) {
    if (t_in_minimap_call) return;
    u8 *const M = MEMBASE;

    const u32 self = c->r[0];
    const u32 param = c->r[1];
    if (!valid_guest_ptr(self) || !valid_guest_ptr(param)) return;

    const u32 ctx = RD32(param + 4);
    if (!valid_guest_ptr(ctx)) return;

    const s32 x0 = (s32)RD32(ctx + 0x12cu);
    const s32 y0 = (s32)RD32(ctx + 0x130u);
    const s32 x1 = (s32)RD32(ctx + 0x134u);
    const s32 y1 = (s32)RD32(ctx + 0x138u);
    const s32 vw = x1 - x0;
    const s32 vh = y1 - y0;

    const u32 vtbl = RD32(self);
    const bool is_bottom = (vw == 320 && vh == 240) || (vw == 240 && vh == 320);
    const bool is_top = (vw == 400 && vh == 240) || (vw == 240 && vh == 400);

    if (g_logged_capture && g_trace_left > 0) {
        g_trace_left--;
        LOG("[minimap] trace %s vtbl=0x%08x ctx=0x%08x cmd=0x%08x view=%u\n",
            is_top ? "TOP" : (is_bottom ? "BOT" : "OTH"), vtbl, ctx, RD32(ctx + 0x14u),
            (RD32(ctx + 0x1d4u) << 26) >> 27);
    }

    // 1. Bottom-screen pass: capture uGUI_Map (or title/load/continue menus), suppress bottom draw, arm top pass.
    if (is_bottom) {
        const u32 bot_cmd_ptr = RD32(ctx + 0x14u);
        std::lock_guard<std::mutex> lk(g_mu);
        g_drawn_this_top_pass = false;
        g_drawn_menu_this_top_pass = false;
        if (bot_cmd_ptr < g_last_bot_cmd_ptr) g_bot_menu_objs.clear();
        g_last_bot_cmd_ptr = bot_cmd_ptr;
        if (is_map_vtbl(vtbl)) {
            g_bot_menu_objs.clear();
            g_stat_bot++;
            g_map_ugui = self;
            g_map_last_seen = std::chrono::steady_clock::now();
            if (!g_logged_capture && (RD32(self + 0x158u) & 1u) && RD32(self + 0xf4u)) {
                g_logged_capture = true;
                g_trace_left = 0;
                LOG("[minimap] captured active uGUI_Map 0x%08x (vtbl=0x%08x flags=0x%08x gui=0x%08x vp=%dx%d)\n",
                    self, vtbl, RD32(self + 0x158u), RD32(self + 0xf4u), vw, vh);
            }
            c->pc = c->r[14];
            return;
        }
        if (is_title_menu_vtbl(vtbl)) {
            if (std::find(g_bot_menu_objs.begin(), g_bot_menu_objs.end(), self) == g_bot_menu_objs.end()) {
                g_bot_menu_objs.push_back(self);
            }
            c->pc = c->r[14];
            return;
        }
        return;
    }

    // 2. Top-screen pass: run per-frame cheats, draw captured title/load/continue menus & uGUI_Map once per top pass.
    if (is_top && !is_map_vtbl(vtbl)) {
        const u32 cmd_ptr = RD32(ctx + 0x14u);
        u32 map_obj = 0;
        std::vector<u32> menu_objs;
        bool draw_menu = false;
        bool run_cheats = false;
        {
            std::lock_guard<std::mutex> lk(g_mu);
            if (cmd_ptr < g_last_top_cmd_ptr) {
                g_drawn_this_top_pass = false;
                g_drawn_menu_this_top_pass = false;
                run_cheats = true;
            }
            g_last_top_cmd_ptr = cmd_ptr;
            if (!g_drawn_menu_this_top_pass && !g_bot_menu_objs.empty()) {
                menu_objs = g_bot_menu_objs;
                g_drawn_menu_this_top_pass = true;
                draw_menu = true;
            }
            if (!g_drawn_this_top_pass && g_map_ugui) {
                map_obj = g_map_ugui;
                g_drawn_this_top_pass = true;
            }
        }
        if (run_cheats) cheats::on_frame(c);
        if (draw_menu) {
            const u32 scr_cfg = RD32(kGlobalScreenCfg);
            if (valid_guest_ptr(scr_cfg)) {
                const u32 saved_x1 = RD32(ctx + 0x134u);
                const u32 saved_y1 = RD32(ctx + 0x138u);
                const u32 saved_scr70 = RD32(scr_cfg + 0x70u);
                const u32 saved_off_x = RD32(scr_cfg + 0x80u);
                const u32 saved_off_y = RD32(scr_cfg + 0x84u);
                const u32 ctx_view = (RD32(ctx + 0x1d4u) << 26) >> 27;
                const u32 patched_scr70 = (saved_scr70 & ~0x0000ff00u) | ((ctx_view & 0xffu) << 8);
                WR32(ctx + 0x134u, (u32)(x0 + 320));
                WR32(ctx + 0x138u, (u32)(y0 + 240));
                WR32(scr_cfg + 0x70u, patched_scr70);
                WR32(scr_cfg + 0x80u, 40u);  // centered horizontally on 400x240 top screen
                WR32(scr_cfg + 0x84u, 0u);
                t_in_minimap_call = true;
                for (u32 obj : menu_objs) {
                    if (!valid_guest_ptr(obj) || !is_title_menu_vtbl(RD32(obj))) continue;
                    const u32 fl = RD32(obj + 0x158u);
                    if (!(fl & 1u) || !RD32(obj + 0xf4u)) continue;
                    WR32(obj + 0x158u, fl | 0x10000u);
                    rt_guest_call(c, kFnGuiDraw2D, obj, param);
                    WR32(obj + 0x158u, fl);
                }
                t_in_minimap_call = false;
                WR32(ctx + 0x134u, saved_x1);
                WR32(ctx + 0x138u, saved_y1);
                WR32(scr_cfg + 0x70u, saved_scr70);
                WR32(scr_cfg + 0x80u, saved_off_x);
                WR32(scr_cfg + 0x84u, saved_off_y);
            }
        }
        if (!map_obj) return;

        if (!valid_guest_ptr(map_obj) || !is_map_vtbl(RD32(map_obj))) return;
        const u32 flags = RD32(map_obj + 0x158u);
        if (!(flags & 1u) || !RD32(map_obj + 0xf4u)) {
            g_stat_skip_flags++;
            return;
        }
        g_stat_top++;
        if ((g_stat_top % 60) == 1) {
            auto f32 = [&](u32 a) {
                u32 u = RD32(a);
                float v;
                memcpy(&v, &u, 4);
                return v;
            };
            LOG("[minimap] stat top=%u bot=%u skip_age=%u skip_flags=%u pos=(%.2f,%.2f,ang=%.2f)\n",
                g_stat_top, g_stat_bot, g_stat_skip_age, g_stat_skip_flags,
                f32(map_obj + 0x1a0u), f32(map_obj + 0x1a4u), f32(map_obj + 0x1a8u));
        }

        const u32 scr_cfg = RD32(kGlobalScreenCfg);
        if (!valid_guest_ptr(scr_cfg)) return;

        const float scale = 0.42f * (std::clamp(g_settings.map_size, 40, 250) / 100.0f);
        const s32 scaled_w = std::max(vw, (int)std::lround((float)vw / scale));
        const s32 scaled_h = std::max(vh, (int)std::lround((float)vh / scale));

        // Logical 400x240 space (default top-right corner, or custom dragged position).
        const float map_w_top = 320.0f * scale;
        const float map_h_top = 240.0f * scale;
        const float top_x = g_settings.map_x >= 0
            ? std::clamp((float)g_settings.map_x, 0.0f, std::max(0.0f, 400.0f - map_w_top))
            : (400.0f - map_w_top - 6.0f);
        const float top_y = g_settings.map_y >= 0
            ? std::clamp((float)g_settings.map_y, 0.0f, std::max(0.0f, 240.0f - map_h_top))
            : 6.0f;
        const s32 off_x = (s32)std::lround(top_x / scale);
        const s32 off_y = (s32)std::lround((top_y - 84.0f) / scale);

        const u32 saved_x1 = RD32(ctx + 0x134u);
        const u32 saved_y1 = RD32(ctx + 0x138u);
        const u32 saved_flags = flags;
        const u32 saved_scr70 = RD32(scr_cfg + 0x70u);
        const u32 saved_off_x = RD32(scr_cfg + 0x80u);
        const u32 saved_off_y = RD32(scr_cfg + 0x84u);

        const u32 ctx_view = (RD32(ctx + 0x1d4u) << 26) >> 27;
        const u32 patched_scr70 = (saved_scr70 & ~0x0000ff00u) | ((ctx_view & 0xffu) << 8);

        if (!g_logged_top_draw) {
            g_logged_top_draw = true;
            LOG("[minimap] drawing on top (%dx%d): scale=%.2f scaled=%dx%d off=(%d,%d) ctx_view=%u scr70=0x%08x\n",
                vw, vh, scale, scaled_w, scaled_h, off_x, off_y, ctx_view, saved_scr70);
        }

        WR32(ctx + 0x134u, (u32)(x0 + scaled_w));
        WR32(ctx + 0x138u, (u32)(y0 + scaled_h));
        WR32(map_obj + 0x158u, saved_flags | 0x10000u);  // DualScreen bit
        WR32(scr_cfg + 0x70u, patched_scr70);
        WR32(scr_cfg + 0x80u, (u32)off_x);
        WR32(scr_cfg + 0x84u, (u32)off_y);

        t_in_minimap_call = true;
        t_drawing_map = true;
        rt_guest_call(c, kFnGuiDraw2D, map_obj, param);
        t_drawing_map = false;
        t_in_minimap_call = false;

        WR32(ctx + 0x134u, saved_x1);
        WR32(ctx + 0x138u, saved_y1);
        WR32(map_obj + 0x158u, saved_flags);
        WR32(scr_cfg + 0x70u, saved_scr70);
        WR32(scr_cfg + 0x80u, saved_off_x);
        WR32(scr_cfg + 0x84u, saved_off_y);

        std::lock_guard<std::mutex> lk(g_mu);
        g_last_top_cmd_ptr = RD32(ctx + 0x14u);
    }
}

}  // namespace

void init() {
    if (g_game.program_id != 0x000400000009ff00ull) return;
    rt_add_dispatch_hook(kFnGuiDraw2D, draw2d_hook);
    rt_add_dispatch_hook(kFnCGuiDraw, gui_draw_hook);
    LOG("[minimap] hooked uGUI::draw2D (0x%08x) for uGUI_Map (0x%08x)\n", kFnGuiDraw2D, kVtblGuiMap);
}

}  // namespace minimap
