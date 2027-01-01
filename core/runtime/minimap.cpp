// Native minimap overlay for Resident Evil: Revelations (000400000009ff00).
// uGUI_Map's constructor (0x493ddc) sets vtable 0x00a4c1e4 and inherits uGUI::draw2D (0x704b00, vtable +0x74).
#include "minimap.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <chrono>
#include <cmath>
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
constexpr u32 kVtblGuiMap = 0x00a4c1e4u;
constexpr u32 kVtblGuiMapBase = 0x00a4c1d0u;
constexpr u32 kGlobalScreenCfg = 0x00adf2f8u;

std::mutex g_mu;
bool g_map_active = false;
u32 g_map_obj = 0;
std::chrono::steady_clock::time_point g_map_last_seen{};
u32 g_last_top_cmd_ptr = 0;
std::vector<u32> g_bot_menu_objs;
u32 g_last_bot_cmd_ptr = 0;
bool g_drawn_menu_this_top_pass = false;
bool g_logged_capture = false;

thread_local bool t_in_minimap_call = false;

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

    // 1. Bottom-screen pass: track active uGUI_Map (let it draw natively on bottom screen),
    //    and capture/redirect title/load/continue menus to the top screen.
    if (is_bottom) {
        const u32 bot_cmd_ptr = RD32(ctx + 0x14u);
        std::lock_guard<std::mutex> lk(g_mu);
        g_drawn_menu_this_top_pass = false;
        if (bot_cmd_ptr < g_last_bot_cmd_ptr) g_bot_menu_objs.clear();
        g_last_bot_cmd_ptr = bot_cmd_ptr;

        if (is_map_vtbl(vtbl)) {
            g_bot_menu_objs.clear();
            const u32 flags = RD32(self + 0x158u);
            const u32 gui = RD32(self + 0xf4u);
            if ((flags & 1u) && gui) {
                g_map_obj = self;
                g_map_active = true;
                g_map_last_seen = std::chrono::steady_clock::now();
                if (!g_logged_capture) {
                    g_logged_capture = true;
                    LOG("[minimap] active uGUI_Map 0x%08x (vtbl=0x%08x flags=0x%08x gui=0x%08x vp=%dx%d)\n",
                        self, vtbl, flags, gui, vw, vh);
                }
            } else if (self == g_map_obj) {
                g_map_active = false;
            }
            return;
        }
        if (is_title_menu_vtbl(vtbl)) {
            g_map_active = false;
            g_map_obj = 0;
            if (std::find(g_bot_menu_objs.begin(), g_bot_menu_objs.end(), self) == g_bot_menu_objs.end()) {
                g_bot_menu_objs.push_back(self);
            }
            c->pc = c->r[14];
            return;
        }
        return;
    }

    // 2. Top-screen pass: run per-frame cheats and draw captured title/load/continue menus once per top pass.
    if (is_top && !is_map_vtbl(vtbl)) {
        const u32 cmd_ptr = RD32(ctx + 0x14u);
        std::vector<u32> menu_objs;
        bool draw_menu = false;
        bool run_cheats = false;
        {
            std::lock_guard<std::mutex> lk(g_mu);
            if (cmd_ptr < g_last_top_cmd_ptr) {
                g_drawn_menu_this_top_pass = false;
                run_cheats = true;
            }
            g_last_top_cmd_ptr = cmd_ptr;
            if (!g_drawn_menu_this_top_pass && !g_bot_menu_objs.empty()) {
                menu_objs = g_bot_menu_objs;
                g_drawn_menu_this_top_pass = true;
                draw_menu = true;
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
    }
}

}  // namespace

void init() {
    if (g_game.program_id != 0x000400000009ff00ull) return;
    rt_add_dispatch_hook(kFnGuiDraw2D, draw2d_hook);
    LOG("[minimap] hooked uGUI::draw2D (0x%08x) for uGUI_Map overlay (0x%08x)\n", kFnGuiDraw2D, kVtblGuiMap);
}

bool is_active() {
    if (g_game.program_id != 0x000400000009ff00ull) return false;
    std::lock_guard<std::mutex> lk(g_mu);
    if (!g_map_active) return false;
    return (std::chrono::steady_clock::now() - g_map_last_seen) < std::chrono::milliseconds(1500);
}

void draw(SDL_Renderer *r, SDL_Texture *bottom, const SDL_FRect &top_r) {
    if (!r || !bottom || top_r.w <= 0 || top_r.h <= 0 || !is_active()) return;

    // Exact map viewport inside the 320x240 bottom screen (excludes weapon/item slots and MENU tab).
    constexpr float kMapSrcX = 93.0f;
    constexpr float kMapSrcY = 84.0f;
    constexpr float kMapSrcW = 197.0f;
    constexpr float kMapSrcH = 148.0f;

    const float s = bottom->w / 320.0f;
    const SDL_FRect src{kMapSrcX * s, kMapSrcY * s, kMapSrcW * s, kMapSrcH * s};

    const float scale = 0.42f * (std::clamp(g_settings.map_size, 40, 250) / 100.0f);
    const float mw = 320.0f * scale;
    const float mh = mw * (kMapSrcH / kMapSrcW);
    const float top_x = g_settings.map_x >= 0
        ? std::clamp((float)g_settings.map_x, 0.0f, std::max(0.0f, 400.0f - mw))
        : (400.0f - mw - 6.0f);
    const float top_y = g_settings.map_y >= 0
        ? std::clamp((float)g_settings.map_y, 0.0f, std::max(0.0f, 240.0f - mh))
        : 6.0f;

    const SDL_FRect dst{
        top_r.x + (top_x / 400.0f) * top_r.w,
        top_r.y + (top_y / 240.0f) * top_r.h,
        (mw / 400.0f) * top_r.w,
        (mh / 240.0f) * top_r.h,
    };

    static SDL_Texture *map_tex = nullptr;
    static int map_tex_w = 0, map_tex_h = 0;
    const int sw = std::max(1, (int)std::lround(src.w));
    const int sh = std::max(1, (int)std::lround(src.h));
    if (!map_tex || map_tex_w != sw || map_tex_h != sh) {
        if (map_tex) SDL_DestroyTexture(map_tex);
        map_tex = SDL_CreateTexture(r, SDL_PIXELFORMAT_ABGR8888, SDL_TEXTUREACCESS_TARGET, sw, sh);
        map_tex_w = sw;
        map_tex_h = sh;
    }

    const float opacity = std::clamp(g_settings.map_opacity / 100.0f, 0.1f, 1.0f);
    SDL_Texture *draw_tex = bottom;
    const SDL_FRect *draw_src = &src;

    if (map_tex) {
        // Flatten bottom texture onto an opaque-alpha target so PICA render-target alpha
        // variations never cause alternating shadows/brightness across frames.
        static const SDL_BlendMode kCopyRgbOpaqueAlpha = SDL_ComposeCustomBlendMode(
            SDL_BLENDFACTOR_ONE, SDL_BLENDFACTOR_ZERO, SDL_BLENDOPERATION_ADD,
            SDL_BLENDFACTOR_ONE, SDL_BLENDFACTOR_ONE, SDL_BLENDOPERATION_MAXIMUM);

        SDL_Texture *prev_target = SDL_GetRenderTarget(r);
        SDL_SetRenderTarget(r, map_tex);
        SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_NONE);
        SDL_SetRenderDrawColor(r, 0, 0, 0, 255);
        SDL_RenderClear(r);
        SDL_SetTextureBlendMode(bottom, kCopyRgbOpaqueAlpha != SDL_BLENDMODE_INVALID ? kCopyRgbOpaqueAlpha : SDL_BLENDMODE_NONE);
        SDL_SetTextureScaleMode(bottom, SDL_SCALEMODE_LINEAR);
        SDL_SetTextureAlphaModFloat(bottom, 1.0f);
        SDL_RenderTexture(r, bottom, &src, nullptr);
        SDL_SetTextureBlendMode(bottom, SDL_BLENDMODE_NONE);
        SDL_SetRenderTarget(r, prev_target);

        draw_tex = map_tex;
        draw_src = nullptr;
    }

    SDL_SetTextureBlendMode(draw_tex, SDL_BLENDMODE_BLEND);
    SDL_SetTextureScaleMode(draw_tex, SDL_SCALEMODE_LINEAR);
    SDL_SetTextureAlphaModFloat(draw_tex, opacity);
    SDL_RenderTexture(r, draw_tex, draw_src, &dst);
    SDL_SetTextureAlphaModFloat(draw_tex, 1.0f);
    SDL_SetTextureBlendMode(draw_tex, SDL_BLENDMODE_NONE);

    SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_BLEND);
    SDL_SetRenderDrawColorFloat(r, 0.7f, 0.85f, 0.9f, 0.45f * opacity);
    SDL_RenderRect(r, &dst);
}

}  // namespace minimap
