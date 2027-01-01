// On-screen controls for touch screens (touch.h): the New 3DS style dark glass controls from the Android options
// overlay design. Seven groups (shoulders-left, shoulders-right, circle-pad, dpad, cstick, abxy, sys) placed by
// fractions of the window; positions, global scale and opacity come from the Android options overlay.
// Drawn with SDL's renderer in window pixels, labels with the system font (runtime/text.h).
#include "touch.h"

#include "platform.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <map>
#include <string>
#include <vector>

#include "frontend.h"
#include "settings.h"
#include "text.h"

namespace touch {
namespace {

SDL_Window *win;
SDL_Renderer *ren;
bool (*bottom_at)(float, float, int &, int &);
int (*pip_at)(float, float);
void (*pip_gesture)(int, int, float, float, float, float);

enum Kind { NONE, PAD, CSTICK, BUTTON, MENU, SWAP, SCREEN, PIP_MOVE, PIP_SIZE, PIP_PINCH };
enum Style { ST_GLASS, ST_TRIGGER, ST_SYS, ST_DPAD, ST_NONE };

struct Control {
    Kind kind;
    uint32_t bit;       // BUTTON: the 3DS button
    const char *label;  // BUTTON: text (nullptr: none)
    SDL_FRect r;        // in window points, after layout scale
    bool round;         // a circle
    float corner;       // rounded rectangle radius in points
    Style style;
    float skew;         // tan of the horizontal skew (triggers)
    SDL_Color text_col;
    float text_px;      // font size in points (before density)
    int group;
};
std::vector<Control> controls;

enum { G_SH_L, G_SH_R, G_CPAD, G_DPAD, G_CSTICK, G_ABXY, G_SYS, G_COUNT };
constexpr float kDefX[G_COUNT] = {0.03f, 0.79f, 0.05f, 0.06f, 0.78f, 0.78f, 0.41f};
constexpr float kDefY[G_COUNT] = {0.04f, 0.04f, 0.30f, 0.65f, 0.25f, 0.50f, 0.90f};

struct LayoutCfg {
    bool custom = false;
    float scale = 1.0f;
    float opacity = 0.78f;
    float x[G_COUNT] = {kDefX[0], kDefX[1], kDefX[2], kDefX[3], kDefX[4], kDefX[5], kDefX[6]};
    float y[G_COUNT] = {kDefY[0], kDefY[1], kDefY[2], kDefY[3], kDefY[4], kDefY[5], kDefY[6]};
    int version = 0;
} layout_cfg;

constexpr float kGrpW[G_COUNT] = {170, 170, 144, 128, 70, 160, 178};
constexpr float kGrpH[G_COUNT] = {44, 44, 144, 128, 70, 160, 28};

float unit;  // the A/B/X/Y button diameter in points (finger slack)
float pad_x, pad_y, pad_r;
float cstick_x, cstick_y, cstick_r;
float scale_pts;  // layout scale (screen size and global scale)
SDL_FRect dpad_box;
SDL_FRect group_box[G_COUNT];  // each group's visual box (in window points)
SDL_FRect area;  // what the screens get (the whole safe area: controls overlay the picture)
int laid_w, laid_h;
SDL_Rect laid_safe;
bool laid_swap, swap_shown, hidden, laid_hidden, menu_tapped, swap_tapped;
int laid_version = -1;

// live editor over the running game: drag groups, adjust opacity/scale, save
struct EditUI {
    float us = 1;
    SDL_FRect panel, btn_cancel, btn_save, btn_reset, sl_op, sl_sc;
} edit_ui;
struct EditBackup {
    float scale = 1.0f, opacity = 0.78f;
    float x[G_COUNT] = {}, y[G_COUNT] = {};
} edit_backup;
bool edit_active = false, hud_edit_active = false, edit_has_finger = false;
int edit_drag = 0;  // 1 group/map, 2 opacity, 3 scale/size, 4 cancel, 5 save, 6 reset
int edit_group = -1;
float edit_off_x = 0, edit_off_y = 0;
SDL_FingerID edit_finger = 0;
struct HudBackup {
    int size = 55, opacity = 30, x = -1, y = -1;
} hud_backup;

struct Finger {
    Kind kind = NONE;
    int control = -1;
    float x = 0, y = 0;  // window points
    uint32_t bits = 0;   // BUTTON: the buttons under it
    int tx = 0, ty = 0;  // SCREEN: bottom-screen pixels
    bool on_pip = false;
};
std::map<SDL_FingerID, Finger> fingers;

// the corner screen's gesture from where its fingers are now
void pip_update(int phase) {
    const Finger *f[2] = {};
    int n = 0, mode = 0;
    for (const auto &[id, g] : fingers)
        if (g.kind == PIP_MOVE || g.kind == PIP_SIZE || g.kind == PIP_PINCH) {
            if (n < 2) f[n++] = &g;
            mode = g.kind == PIP_MOVE ? 1 : g.kind == PIP_SIZE ? 2 : 3;
        }
    if (!n || !pip_gesture) return;
    pip_gesture(mode, phase, f[0]->x, f[0]->y, f[n - 1]->x, f[n - 1]->y);
}

// two fingers on the corner screen: a pinch (the ones moving it, resizing it or touching its picture stop)
void start_pinch() {
    pip_update(2);
    for (auto &[id, g] : fingers)
        if (g.kind == PIP_MOVE || g.kind == PIP_SIZE || (g.kind == SCREEN && g.on_pip)) g.kind = PIP_PINCH;
    pip_update(0);
}

// how far a point is outside a control (negative inside)
float distance(const Control &c, float x, float y) {
    const float cx = c.r.x + c.r.w / 2, cy = c.r.y + c.r.h / 2;
    const float rad = c.round ? c.r.w / 2 : std::min(c.corner, std::min(c.r.w, c.r.h) / 2);
    const float hx = std::max(0.0f, c.r.w / 2 - rad), hy = std::max(0.0f, c.r.h / 2 - rad);
    const float px = std::clamp(x, cx - hx, cx + hx);
    const float py = std::clamp(y, cy - hy, cy + hy);
    return std::hypot(x - px, y - py) - rad;
}

void lay_out() {
    int W = 0, H = 0;
    SDL_GetWindowSize(win, &W, &H);
    SDL_Rect safe;
    if (!SDL_GetWindowSafeArea(win, &safe) || safe.w <= 0) safe = {0, 0, W, H};
    if (W == laid_w && H == laid_h && SDL_RectsEqual(&safe, &laid_safe) && swap_shown == laid_swap &&
        hidden == laid_hidden && layout_cfg.version == laid_version)
        return;
    laid_w = W;
    laid_h = H;
    laid_safe = safe;
    laid_swap = swap_shown;
    laid_hidden = hidden;
    laid_version = layout_cfg.version;

    const float S = std::clamp(std::min(W, H) / 450.0f, 0.8f, 3.5f) * layout_cfg.scale;
    scale_pts = S;
    const float sx = safe.x, sy = safe.y, sw = safe.w, sh = safe.h;
    area = {sx, sy, sw, sh};
    controls.clear();

    // place an unscaled group box (w x h points) by its fraction, scaled around its centre like the HTML overlay
    SDL_FRect b;
    auto place = [&](int g, float w, float h, SDL_FRect &out) {
        const float vw = w * S, vh = h * S;
        float vx = sx + layout_cfg.x[g] * sw + 0.5f * (w - vw);
        float vy = sy + layout_cfg.y[g] * sh + 0.5f * (h - vh);
        vx = std::clamp(vx, sx, std::max(sx, sx + sw - vw));
        vy = std::clamp(vy, sy, std::max(sy, sy + sh - vh));
        out = {vx, vy, vw, vh};
        group_box[g] = out;
    };
    const float k10 = std::tan(10.0f * (float)M_PI / 180.0f);

    // shoulders: L / ZL on the left, ZR / R on the right (skewed triggers)
    place(G_SH_L, 170, 44, b);
    controls.push_back({BUTTON, BTN_L, "L", {b.x, b.y, 96 * S, 44 * S}, false, 12 * S, ST_TRIGGER, -k10, {244, 244, 245, 255}, 15, G_SH_L});
    controls.push_back({BUTTON, BTN_ZL, "ZL", {b.x + 106 * S, b.y + 2 * S, 64 * S, 40 * S}, false, 11 * S, ST_TRIGGER, -k10, {212, 212, 216, 255}, 13, G_SH_L});
    place(G_SH_R, 170, 44, b);
    controls.push_back({BUTTON, BTN_ZR, "ZR", {b.x, b.y + 2 * S, 64 * S, 40 * S}, false, 11 * S, ST_TRIGGER, k10, {212, 212, 216, 255}, 13, G_SH_R});
    controls.push_back({BUTTON, BTN_R, "R", {b.x + 74 * S, b.y, 96 * S, 44 * S}, false, 12 * S, ST_TRIGGER, k10, {244, 244, 245, 255}, 15, G_SH_R});

    // circle pad
    place(G_CPAD, 144, 144, b);
    pad_x = b.x + b.w / 2;
    pad_y = b.y + b.h / 2;
    pad_r = 72 * S;
    controls.push_back({PAD, 0, nullptr, b, true, 0, ST_NONE, 0, {255, 255, 255, 255}, 0, G_CPAD});

    // d-pad (cross, arms as hit zones from the 120x120 SVG viewbox)
    place(G_DPAD, 128, 128, b);
    dpad_box = b;
    const float dk = (128.0f / 120.0f) * S;
    auto dp = [&](uint32_t bit, float x0, float y0, float x1, float y1) {
        controls.push_back({BUTTON, bit, nullptr, {b.x + x0 * dk, b.y + y0 * dk, (x1 - x0) * dk, (y1 - y0) * dk},
                            false, 6 * S, ST_DPAD, 0, {255, 255, 255, 255}, 0, G_DPAD});
    };
    dp(BTN_UP, 45, 7, 75, 44);
    dp(BTN_DOWN, 45, 76, 75, 113);
    dp(BTN_LEFT, 7, 45, 44, 75);
    dp(BTN_RIGHT, 76, 45, 113, 75);

    // C-stick
    place(G_CSTICK, 70, 70, b);
    cstick_x = b.x + b.w / 2;
    cstick_y = b.y + b.h / 2;
    cstick_r = 35 * S;
    controls.push_back({CSTICK, 0, nullptr, b, true, 0, ST_NONE, 0, {255, 255, 255, 255}, 0, G_CSTICK});

    // A B X Y (diamond in a 160x160 box; buttons 52 diameter)
    place(G_ABXY, 160, 160, b);
    const float br = 26 * S;
    auto face = [&](uint32_t bit, const char *label, float dx, float dy, SDL_Color col) {
        const float cx = b.x + dx * S, cy = b.y + dy * S;
        controls.push_back({BUTTON, bit, label, {cx - br, cy - br, 2 * br, 2 * br}, true, br, ST_GLASS, 0, col, 20, G_ABXY});
    };
    face(BTN_X, "X", 80, 26, {96, 165, 250, 255});
    face(BTN_Y, "Y", 26, 80, {74, 222, 128, 255});
    face(BTN_A, "A", 134, 80, {248, 113, 113, 255});
    face(BTN_B, "B", 80, 134, {250, 204, 21, 255});

    // SELECT / START pills
    place(G_SYS, 178, 28, b);
    controls.push_back({BUTTON, BTN_SELECT, "SELECT", {b.x, b.y, 86 * S, 28 * S}, false, 14 * S, ST_SYS, 0, {228, 228, 231, 255}, 11.5f, G_SYS});
    controls.push_back({BUTTON, BTN_START, "START", {b.x + 102 * S, b.y, 76 * S, 28 * S}, false, 14 * S, ST_SYS, 0, {228, 228, 231, 255}, 11.5f, G_SYS});

    // swap button (single-screen layouts), like the gear in the overlay: top centre
    if (swap_shown) {
        const float d = 36 * S;
        controls.push_back({SWAP, 0, nullptr, {sx + sw / 2 - d / 2, sy + 12 * S, d, d}, true, 0, ST_NONE, 0,
                            {255, 255, 255, 255}, 0, -1});
    }
    unit = 52 * S;
}

bool in_rect(SDL_FRect r, float x, float y, float pad = 0) {
    return x >= r.x - pad && x <= r.x + r.w + pad && y >= r.y - pad && y <= r.y + r.h + pad;
}

void compute_edit_ui() {
    int W = 0, H = 0;
    SDL_GetWindowSize(win, &W, &H);
    const float us = std::clamp(std::min(W, H) / 450.0f, 0.8f, 3.5f);
    edit_ui.us = us;
    const float px = laid_safe.x + (laid_safe.w - 380 * us) / 2, py = laid_safe.y + 12 * us;
    auto R = [&](float x, float y, float w, float h) { return SDL_FRect{px + x * us, py + y * us, w * us, h * us}; };
    edit_ui.panel = R(0, 0, 380, 118);
    edit_ui.btn_cancel = R(252, 8, 58, 20);
    edit_ui.btn_save = R(316, 8, 50, 20);
    edit_ui.btn_reset = R(14, 88, 104, 20);
    edit_ui.sl_op = R(92, 37, 218, 6);
    edit_ui.sl_sc = R(92, 63, 218, 6);
}

void edit_finish() {
    edit_active = false;
    hud_edit_active = false;
    edit_drag = 0;
    edit_group = -1;
    edit_has_finger = false;
    fingers.clear();
}

SDL_FRect hud_map_box() {
    const float scale = 0.42f * (std::clamp(g_settings.map_size, 40, 250) / 100.0f);
    const float mw = 320.0f * scale, mh = 240.0f * scale;
    const float mx = g_settings.map_x >= 0
        ? std::clamp((float)g_settings.map_x, 0.0f, std::max(0.0f, 400.0f - mw))
        : (400.0f - mw - 6.0f);
    const float my = g_settings.map_y >= 0
        ? std::clamp((float)g_settings.map_y, 0.0f, std::max(0.0f, 240.0f - mh))
        : 6.0f;
#ifdef __ANDROID__
    const float ax = 0.0f, ay = 0.0f, aw = std::max(1.0f, (float)laid_w), ah = std::max(1.0f, (float)laid_h);
#else
    const float ax = area.x, ay = area.y, aw = std::max(1.0f, area.w), ah = std::max(1.0f, area.h);
#endif
    return {ax + (mx / 400.0f) * aw, ay + (my / 240.0f) * ah,
            (mw / 400.0f) * aw, (mh / 240.0f) * ah};
}

void hud_apply_slider(int which, float x) {
    if (which == 2) {
        const float t = std::clamp((x - edit_ui.sl_op.x) / std::max(1.0f, edit_ui.sl_op.w), 0.0f, 1.0f);
        g_settings.map_opacity = std::clamp((int)std::lround(10.0f + t * 90.0f), 10, 100);
    } else {
        const float t = std::clamp((x - edit_ui.sl_sc.x) / std::max(1.0f, edit_ui.sl_sc.w), 0.0f, 1.0f);
        g_settings.map_size = std::clamp((int)std::lround(40.0f + t * 210.0f), 40, 250);
    }
}

void hud_drag_map(float x, float y) {
    const float scale = 0.42f * (std::clamp(g_settings.map_size, 40, 250) / 100.0f);
    const float mw = 320.0f * scale, mh = 240.0f * scale;
#ifdef __ANDROID__
    const float ax = 0.0f, ay = 0.0f, aw = std::max(1.0f, (float)laid_w), ah = std::max(1.0f, (float)laid_h);
#else
    const float ax = area.x, ay = area.y, aw = std::max(1.0f, area.w), ah = std::max(1.0f, area.h);
#endif
    const float nx = ((x - edit_off_x - ax) / aw) * 400.0f;
    const float ny = ((y - edit_off_y - ay) / ah) * 240.0f;
    g_settings.map_x = (int)std::lround(std::clamp(nx, 0.0f, std::max(0.0f, 400.0f - mw)));
    g_settings.map_y = (int)std::lround(std::clamp(ny, 0.0f, std::max(0.0f, 240.0f - mh)));
}

void hud_do_save() {
    settings_save();
    edit_finish();
}

void hud_do_cancel() {
    g_settings.map_size = hud_backup.size;
    g_settings.map_opacity = hud_backup.opacity;
    g_settings.map_x = hud_backup.x;
    g_settings.map_y = hud_backup.y;
    edit_finish();
}

void hud_do_reset() {
    g_settings.map_size = 55;
    g_settings.map_opacity = 30;
    g_settings.map_x = -1;
    g_settings.map_y = -1;
}

bool handle_hud_edit_event(const SDL_Event &ev) {
    compute_edit_ui();
    const float x = ev.tfinger.x * laid_w, y = ev.tfinger.y * laid_h;
    const SDL_FingerID id = ev.tfinger.fingerID;
    const SDL_FRect mbox = hud_map_box();
    if (ev.type == SDL_EVENT_FINGER_DOWN) {
        if (edit_has_finger) return true;
        edit_has_finger = true;
        edit_finger = id;
        edit_drag = 0;
        const float spad = 10 * edit_ui.us;
        if (in_rect(edit_ui.sl_op, x, y, spad)) {
            edit_drag = 2;
            hud_apply_slider(2, x);
        } else if (in_rect(edit_ui.sl_sc, x, y, spad)) {
            edit_drag = 3;
            hud_apply_slider(3, x);
        } else if (in_rect(edit_ui.btn_cancel, x, y)) {
            edit_drag = 4;
        } else if (in_rect(edit_ui.btn_save, x, y)) {
            edit_drag = 5;
        } else if (in_rect(edit_ui.btn_reset, x, y)) {
            edit_drag = 6;
        } else if (!in_rect(edit_ui.panel, x, y)) {
            if (in_rect(mbox, x, y, 16 * edit_ui.us)) {
                edit_drag = 1;
                edit_off_x = x - mbox.x;
                edit_off_y = y - mbox.y;
            }
        }
        return true;
    }
    if (!edit_has_finger || id != edit_finger) return true;
    if (ev.type == SDL_EVENT_FINGER_MOTION) {
        if (edit_drag == 1) hud_drag_map(x, y);
        else if (edit_drag == 2) hud_apply_slider(2, x);
        else if (edit_drag == 3) hud_apply_slider(3, x);
        return true;
    }
    if (ev.type == SDL_EVENT_FINGER_UP) {
        const int drag = edit_drag;
        edit_drag = 0;
        edit_has_finger = false;
        if (drag == 4 && in_rect(edit_ui.btn_cancel, x, y)) {
            hud_do_cancel();
            return true;
        }
        if (drag == 5 && in_rect(edit_ui.btn_save, x, y)) {
            hud_do_save();
            return true;
        }
        if (drag == 6 && in_rect(edit_ui.btn_reset, x, y)) {
            hud_do_reset();
            return true;
        }
    }
    edit_drag = 0;
    edit_has_finger = false;
    return true;
}

void edit_apply_slider(int which, float x) {
    if (which == 2) {
        const float t = std::clamp((x - edit_ui.sl_op.x) / std::max(1.0f, edit_ui.sl_op.w), 0.0f, 1.0f);
        layout_cfg.opacity = 0.20f + t * 0.80f;
    } else {
        const float t = std::clamp((x - edit_ui.sl_sc.x) / std::max(1.0f, edit_ui.sl_sc.w), 0.0f, 1.0f);
        layout_cfg.scale = std::clamp(0.65f + t * 0.75f, 0.65f, 1.40f);
    }
    layout_cfg.version++;
}

void edit_drag_group(float x, float y) {
    if (edit_group < 0 || edit_group >= G_COUNT) return;
    const float S = scale_pts;
    const float w = kGrpW[edit_group], h = kGrpH[edit_group], vw = w * S, vh = h * S;
    const float sx = laid_safe.x, sy = laid_safe.y, sw = laid_safe.w, sh = laid_safe.h;
    const float vx = std::clamp(x - edit_off_x, sx, std::max(sx, sx + sw - vw));
    const float vy = std::clamp(y - edit_off_y, sy, std::max(sy, sy + sh - vh));
    layout_cfg.x[edit_group] = std::clamp((vx - sx - 0.5f * (w - vw)) / sw, 0.0f, 1.0f);
    layout_cfg.y[edit_group] = std::clamp((vy - sy - 0.5f * (h - vh)) / sh, 0.0f, 1.0f);
    layout_cfg.version++;
}

void edit_do_save() {
    float xs[G_COUNT], ys[G_COUNT];
    for (int i = 0; i < G_COUNT; i++) {
        xs[i] = layout_cfg.x[i];
        ys[i] = layout_cfg.y[i];
    }
    platform::save_controls(layout_cfg.scale, layout_cfg.opacity, xs, ys, G_COUNT);
    edit_finish();
}

void edit_do_cancel() {
    layout_cfg.scale = edit_backup.scale;
    layout_cfg.opacity = edit_backup.opacity;
    for (int i = 0; i < G_COUNT; i++) {
        layout_cfg.x[i] = edit_backup.x[i];
        layout_cfg.y[i] = edit_backup.y[i];
    }
    layout_cfg.version++;
    edit_finish();
}

void edit_do_reset() {
    layout_cfg.scale = 1.0f;
    layout_cfg.opacity = 0.78f;
    for (int i = 0; i < G_COUNT; i++) {
        layout_cfg.x[i] = kDefX[i];
        layout_cfg.y[i] = kDefY[i];
    }
    layout_cfg.version++;
}

bool handle_edit_event(const SDL_Event &ev) {
    compute_edit_ui();
    const float x = ev.tfinger.x * laid_w, y = ev.tfinger.y * laid_h;
    const SDL_FingerID id = ev.tfinger.fingerID;
    if (ev.type == SDL_EVENT_FINGER_DOWN) {
        if (edit_has_finger) return true;
        edit_has_finger = true;
        edit_finger = id;
        edit_drag = 0;
        edit_group = -1;
        const float spad = 10 * edit_ui.us;
        if (in_rect(edit_ui.sl_op, x, y, spad)) {
            edit_drag = 2;
            edit_apply_slider(2, x);
        } else if (in_rect(edit_ui.sl_sc, x, y, spad)) {
            edit_drag = 3;
            edit_apply_slider(3, x);
        } else if (in_rect(edit_ui.btn_cancel, x, y)) {
            edit_drag = 4;
        } else if (in_rect(edit_ui.btn_save, x, y)) {
            edit_drag = 5;
        } else if (in_rect(edit_ui.btn_reset, x, y)) {
            edit_drag = 6;
        } else if (!in_rect(edit_ui.panel, x, y)) {
            const float m = 8 * edit_ui.us;
            for (int g = G_COUNT - 1; g >= 0; g--) {
                if (in_rect(group_box[g], x, y, m)) {
                    edit_drag = 1;
                    edit_group = g;
                    edit_off_x = x - group_box[g].x;
                    edit_off_y = y - group_box[g].y;
                    break;
                }
            }
        }
        return true;
    }
    if (!edit_has_finger || id != edit_finger) return true;
    if (ev.type == SDL_EVENT_FINGER_MOTION) {
        if (edit_drag == 1) edit_drag_group(x, y);
        else if (edit_drag == 2) edit_apply_slider(2, x);
        else if (edit_drag == 3) edit_apply_slider(3, x);
        return true;
    }
    if (ev.type == SDL_EVENT_FINGER_UP) {
        const int drag = edit_drag;
        edit_drag = 0;
        edit_group = -1;
        edit_has_finger = false;
        if (drag == 4 && in_rect(edit_ui.btn_cancel, x, y)) {
            edit_do_cancel();
            return true;
        }
        if (drag == 5 && in_rect(edit_ui.btn_save, x, y)) {
            edit_do_save();
            return true;
        }
        if (drag == 6 && in_rect(edit_ui.btn_reset, x, y)) {
            edit_do_reset();
            return true;
        }
    }
    edit_drag = 0;
    edit_group = -1;
    edit_has_finger = false;
    return true;
}

// the control a finger going down at a point takes (-1: none), allowing a little slack around each
int hit(float x, float y) {
    int best = -1;
    float best_d = 0;
    for (int i = 0; i < (int)controls.size(); i++) {
        const Control &c = controls[i];
        const float d = distance(c, x, y);
        const float slack = (c.kind == PAD || c.kind == CSTICK) ? 0.25f * unit : 0.2f * unit;
        if (d < slack && (best < 0 || d < best_d)) {
            best = i;
            best_d = d;
        }
    }
    return best;
}

// the buttons under a finger that went down on a button: a round one can press its neighbour too when the
// finger is between them (A+B, ...); the others only their own
uint32_t buttons_under(const Finger &f) {
    const Control &c = controls[f.control];
    if (!c.round || c.style != ST_GLASS) return c.bit;
    uint32_t bits = 0;
    for (const Control &o : controls)
        if (o.kind == BUTTON && o.round && o.style == ST_GLASS && distance(o, f.x, f.y) < 0.25f * unit) bits |= o.bit;
    return bits;
}

// a stick's position for a finger, -1..1 on each axis (y down); full deflection at 2*r*ratio from the centre
void stick_vector(float sx, float sy, float sr, float ratio, const Finger &f, float &vx, float &vy) {
    const float maxd = 2 * sr * ratio;
    if (maxd <= 0) {
        vx = vy = 0;
        return;
    }
    vx = (f.x - sx) / maxd;
    vy = (f.y - sy) / maxd;
    const float len = std::hypot(vx, vy);
    if (len > 1) {
        vx /= len;
        vy /= len;
    }
}

void pad_vector(const Finger &f, float &vx, float &vy) { stick_vector(pad_x, pad_y, pad_r, 0.34f, f, vx, vy); }
void cstick_vector(const Finger &f, float &vx, float &vy) { stick_vector(cstick_x, cstick_y, cstick_r, 0.30f, f, vx, vy); }

// ---- drawing (window pixels)
std::map<std::string, text::Texture> labels;

const text::Texture &label(const char *s, float px, SDL_Color col) {
    char key[160];
    snprintf(key, sizeof key, "%s|%.0f|%d,%d,%d", s, px, col.r, col.g, col.b);
    auto it = labels.find(key);
    if (it != labels.end()) return it->second;
    return labels[key] = text::render(ren, s, px, col, true);
}

SDL_FRect to_px(SDL_FRect r, float d) { return {r.x * d, r.y * d, r.w * d, r.h * d}; }
SDL_FRect expand(SDL_FRect r, float t) { return {r.x - t, r.y - t, r.w + 2 * t, r.h + 2 * t}; }

// the outline of a rounded rectangle (a circle when the radius is half its size), inset by `in`, skewed by `skew`
std::vector<SDL_FPoint> outline(SDL_FRect r, float rad, float in, float skew) {
    const float cy0 = r.y + r.h / 2;
    r = {r.x + in, r.y + in, std::max(0.0f, r.w - 2 * in), std::max(0.0f, r.h - 2 * in)};
    rad = std::clamp(rad - in, 0.0f, std::min(r.w, r.h) / 2);
    const float cxs[4] = {r.x + r.w - rad, r.x + rad, r.x + rad, r.x + r.w - rad};
    const float cys[4] = {r.y + rad, r.y + rad, r.y + r.h - rad, r.y + r.h - rad};
    constexpr int kSteps = 8;
    std::vector<SDL_FPoint> p;
    p.reserve(4 * (kSteps + 1));
    for (int q = 0; q < 4; q++)
        for (int i = 0; i <= kSteps; i++) {
            const float a = (float)M_PI / 2 * (q + (float)i / kSteps);
            SDL_FPoint pt{cxs[q] + rad * std::cos(a), cys[q] - rad * std::sin(a)};
            if (skew != 0) pt.x += skew * (pt.y - cy0);
            p.push_back(pt);
        }
    return p;
}

void fill(const SDL_FRect &r, float rad, SDL_FColor c, float skew = 0) {
    const std::vector<SDL_FPoint> p = outline(r, rad, 0, skew);
    SDL_FPoint mid{r.x + r.w / 2, r.y + r.h / 2};
    if (skew != 0) mid.x += skew * (mid.y - (r.y + r.h / 2));
    std::vector<SDL_Vertex> v{{{mid.x, mid.y}, c, {}}};
    for (const auto &q : p) v.push_back({q, c, {}});
    std::vector<int> idx;
    for (int i = 0; i < (int)p.size(); i++) idx.insert(idx.end(), {0, 1 + i, 1 + (i + 1) % (int)p.size()});
    SDL_RenderGeometry(ren, nullptr, v.data(), (int)v.size(), idx.data(), (int)idx.size());
}

void stroke(const SDL_FRect &r, float rad, float t, SDL_FColor c, float skew = 0) {
    const std::vector<SDL_FPoint> o = outline(r, rad, 0, skew), in = outline(r, rad, t, skew);
    std::vector<SDL_Vertex> v;
    for (size_t i = 0; i < o.size(); i++) {
        v.push_back({o[i], c, {}});
        v.push_back({in[i], c, {}});
    }
    std::vector<int> idx;
    const int n = (int)o.size();
    for (int i = 0; i < n; i++) {
        const int a = 2 * i, b = 2 * ((i + 1) % n);
        idx.insert(idx.end(), {a, a + 1, b, b, a + 1, b + 1});
    }
    SDL_RenderGeometry(ren, nullptr, v.data(), (int)v.size(), idx.data(), (int)idx.size());
}

// a disc with a radial highlight (the near point `hl*` has the inner colour, the rim the outer one)
void gradient_circle(float cx, float cy, float r, float hlx, float hly, SDL_FColor inner, SDL_FColor outer) {
    constexpr int N = 40;
    std::vector<SDL_Vertex> v;
    v.reserve(N + 1);
    v.push_back({{hlx, hly}, inner, {}});
    for (int i = 0; i < N; i++) {
        const float a = 2 * (float)M_PI * i / N;
        v.push_back({{cx + r * std::cos(a), cy + r * std::sin(a)}, outer, {}});
    }
    std::vector<int> idx;
    for (int i = 0; i < N; i++) idx.insert(idx.end(), {0, 1 + i, 1 + (i + 1) % N});
    SDL_RenderGeometry(ren, nullptr, v.data(), (int)v.size(), idx.data(), (int)idx.size());
}

void fill_tri(SDL_FPoint a, SDL_FPoint b, SDL_FPoint c, SDL_FColor col) {
    SDL_Vertex v[3] = {{a, col, {}}, {b, col, {}}, {c, col, {}}};
    SDL_RenderGeometry(ren, nullptr, v, 3, nullptr, 0);
}

void dashed_box(const SDL_FRect &r, float dash, float gap, float thick, SDL_FColor c) {
    auto hline = [&](float x0, float x1, float y) {
        for (float x = x0; x < x1; x += dash + gap) {
            const float len = std::min(dash, x1 - x);
            fill({x, y - thick / 2, len, thick}, 0, c);
        }
    };
    auto vline = [&](float x, float y0, float y1) {
        for (float y = y0; y < y1; y += dash + gap) {
            const float len = std::min(dash, y1 - y);
            fill({x - thick / 2, y, thick, len}, 0, c);
        }
    };
    hline(r.x, r.x + r.w, r.y);
    hline(r.x, r.x + r.w, r.y + r.h);
    vline(r.x, r.y, r.y + r.h);
    vline(r.x + r.w, r.y, r.y + r.h);
}

void draw_label(float mx, float my, const char *s, float px, SDL_Color col, float alpha) {
    const text::Texture &t = label(s, std::max(1.0f, std::round(px)), col);
    SDL_SetTextureAlphaModFloat(t.tex, alpha);
    const SDL_FRect at{std::round(mx - t.w / 2.0f), std::round(my - t.h / 2.0f), (float)t.w, (float)t.h};
    SDL_RenderTexture(ren, t.tex, nullptr, &at);
}

void draw_label_left(float x, float cy, const char *s, float px, SDL_Color col, float alpha) {
    const text::Texture &t = label(s, std::max(1.0f, std::round(px)), col);
    SDL_SetTextureAlphaModFloat(t.tex, alpha);
    const SDL_FRect at{std::round(x), std::round(cy - t.h / 2.0f), (float)t.w, (float)t.h};
    SDL_RenderTexture(ren, t.tex, nullptr, &at);
}

}  // namespace

bool enabled() {
#if defined(__ANDROID__)
    static const bool on = true;
#else
    static const bool on = TARGET_OS_IOS || getenv("RECOMP_TOUCH");
#endif
    return on;
}

void init(SDL_Window *window, SDL_Renderer *renderer) {
    win = window;
    ren = renderer;
}

SDL_FRect screen_area() {
    lay_out();
    return area;
}

void set_bottom_screen_mapper(bool (*map)(float, float, int &, int &)) { bottom_at = map; }
void set_pip_hooks(int (*at)(float, float), void (*gesture)(int, int, float, float, float, float)) {
    pip_at = at;
    pip_gesture = gesture;
}
void gamepad(bool in_use) { hidden = in_use; }
void set_swap_shown(bool on) { swap_shown = on; }
void reset() {
    pip_update(2);
    fingers.clear();
}

void set_edit_mode(bool on) {
    if (on) {
        if (edit_active) return;
        hud_edit_active = false;
        edit_backup.scale = layout_cfg.scale;
        edit_backup.opacity = layout_cfg.opacity;
        for (int i = 0; i < G_COUNT; i++) {
            edit_backup.x[i] = layout_cfg.x[i];
            edit_backup.y[i] = layout_cfg.y[i];
        }
        edit_active = true;
        edit_drag = 0;
        edit_group = -1;
        edit_has_finger = false;
        fingers.clear();
    } else {
        if (!edit_active) return;
        edit_finish();
    }
    layout_cfg.version++;
}

void set_hud_edit_mode(bool on) {
    if (on) {
        if (hud_edit_active) return;
        edit_active = false;
        hud_backup = {g_settings.map_size, g_settings.map_opacity, g_settings.map_x, g_settings.map_y};
        hud_edit_active = true;
        edit_drag = 0;
        edit_group = -1;
        edit_has_finger = false;
        fingers.clear();
    } else {
        if (!hud_edit_active) return;
        edit_finish();
    }
}

void set_custom_layout(bool enabled, float scale, float opacity, const float *xs, const float *ys) {
    layout_cfg.custom = enabled;
    if (!enabled) {
        layout_cfg.scale = 1.0f;
        layout_cfg.opacity = 0.78f;
        for (int i = 0; i < G_COUNT; i++) {
            layout_cfg.x[i] = kDefX[i];
            layout_cfg.y[i] = kDefY[i];
        }
    } else {
        layout_cfg.scale = std::clamp(scale, 0.65f, 1.40f);
        layout_cfg.opacity = std::clamp(opacity, 0.2f, 1.0f);
        for (int i = 0; i < G_COUNT; i++) {
            layout_cfg.x[i] = std::clamp(xs ? xs[i] : kDefX[i], 0.0f, 1.0f);
            layout_cfg.y[i] = std::clamp(ys ? ys[i] : kDefY[i], 0.0f, 1.0f);
        }
    }
    layout_cfg.version++;
}

bool take_menu() {
    menu_tapped = false;
    return false;
}

bool take_swap() {
    const bool t = swap_tapped;
    swap_tapped = false;
    return t;
}

bool handle_event(const SDL_Event &ev) {
    if (ev.type != SDL_EVENT_FINGER_DOWN && ev.type != SDL_EVENT_FINGER_MOTION && ev.type != SDL_EVENT_FINGER_UP &&
        ev.type != SDL_EVENT_FINGER_CANCELED)
        return false;
    lay_out();
    if (hud_edit_active) return handle_hud_edit_event(ev);
    if (edit_active) return handle_edit_event(ev);
    const float x = ev.tfinger.x * laid_w, y = ev.tfinger.y * laid_h;
    const SDL_FingerID id = ev.tfinger.fingerID;
    if (ev.type == SDL_EVENT_FINGER_DOWN) {
        hidden = false;
        Finger f;
        f.x = x;
        f.y = y;
        f.control = hit(x, y);
        const int pip = f.control < 0 && pip_at ? pip_at(x, y) : 0;
        const bool pip_busy = std::any_of(fingers.begin(), fingers.end(), [](const auto &g) {
            return g.second.kind == PIP_MOVE || g.second.kind == PIP_SIZE || g.second.kind == PIP_PINCH;
        });
        const bool second_on_pip = pip == 1 && std::any_of(fingers.begin(), fingers.end(), [](const auto &g) {
            return g.second.kind == SCREEN && g.second.on_pip;
        });
        if (f.control >= 0) {
            f.kind = controls[f.control].kind;
            if (f.kind == BUTTON) f.bits = buttons_under(f);
        } else if (pip_busy || second_on_pip) {  // another finger on the corner screen: a pinch
            f.kind = PIP_PINCH;
            fingers[id] = f;
            start_pinch();
            return true;
        } else if (pip == 2 || pip == 3) {
            f.kind = pip == 2 ? PIP_MOVE : PIP_SIZE;
            fingers[id] = f;
            pip_update(0);
            return true;
        } else if (bottom_at && bottom_at(x, y, f.tx, f.ty)) {
            f.kind = SCREEN;
            f.on_pip = pip == 1;
        }
        fingers[id] = f;
        return true;
    }
    auto it = fingers.find(id);
    if (it == fingers.end()) return true;
    Finger &f = it->second;
    f.x = x;
    f.y = y;
    if (ev.type == SDL_EVENT_FINGER_MOTION) {
        if (f.kind == PIP_MOVE || f.kind == PIP_SIZE || f.kind == PIP_PINCH) pip_update(1);
        if (f.kind == BUTTON) f.bits = buttons_under(f);
        if (f.kind == SCREEN) {
            int tx, ty;
            if (bottom_at && bottom_at(x, y, tx, ty)) {  // (off the screen: where it left)
                f.tx = tx;
                f.ty = ty;
            }
        }
        return true;
    }
    // lifted: the menu and swap buttons act when the finger comes up on them
    if (ev.type == SDL_EVENT_FINGER_UP && (f.kind == MENU || f.kind == SWAP) &&
        distance(controls[f.control], x, y) < 0.4f * unit)
        (f.kind == MENU ? menu_tapped : swap_tapped) = true;
    if (f.kind == PIP_MOVE || f.kind == PIP_SIZE || f.kind == PIP_PINCH) {
        pip_update(2);
        for (auto &[gid, g] : fingers)
            if (g.kind == PIP_PINCH) g.kind = NONE;
    }
    fingers.erase(id);
    return true;
}

void poll(uint32_t &buttons, int16_t &cx, int16_t &cy, bool &touched, uint16_t &tx, uint16_t &ty) {
    for (const auto &[id, f] : fingers) {
        if (f.kind == BUTTON) buttons |= f.bits;
        if (f.kind == PAD) {
            float vx, vy;
            pad_vector(f, vx, vy);
            if (std::hypot(vx, vy) > 0.12f) {  // a small dead zone around the middle
                cx = (int16_t)std::lround(vx * 155);
                cy = (int16_t)std::lround(-vy * 155);
            }
        }
        if (f.kind == SCREEN && !touched) {
            touched = true;
            tx = (uint16_t)std::clamp(f.tx, 0, 319);
            ty = (uint16_t)std::clamp(f.ty, 0, 239);
        }
    }
}

void right_stick(float &rx, float &ry) {
    rx = ry = 0;
    for (const auto &[id, f] : fingers) {
        if (f.kind == CSTICK) {
            float vx = 0, vy = 0;
            cstick_vector(f, vx, vy);
            rx = vx;
            ry = -vy;  // up is positive
            return;
        }
    }
}

void draw() {
    if (hidden) return;
    lay_out();
    int lw, lh;
    SDL_RendererLogicalPresentation mode;
    SDL_GetRenderLogicalPresentation(ren, &lw, &lh, &mode);
    SDL_SetRenderLogicalPresentation(ren, 0, 0, SDL_LOGICAL_PRESENTATION_DISABLED);
    SDL_SetRenderDrawBlendMode(ren, SDL_BLENDMODE_BLEND);

    const float d = SDL_GetWindowPixelDensity(win);
    const float S = scale_pts * d;  // pixels per design point at scale 1
    const float line = std::max(1.0f, 1.5f * S);
    const float op = layout_cfg.opacity;
    uint32_t held = 0;
    const Finger *pad_finger = nullptr;
    const Finger *cstick_finger = nullptr;
    bool swap_down = false;
    for (const auto &[id, f] : fingers) {
        if (f.kind == BUTTON) held |= f.bits;
        if (f.kind == PAD) pad_finger = &f;
        if (f.kind == CSTICK) cstick_finger = &f;
        if (f.kind == SWAP) swap_down = true;
    }
    auto col = [&](float r, float g, float b, float a) { return SDL_FColor{r / 255.0f, g / 255.0f, b / 255.0f, a * op}; };
    const SDL_FColor glass_bg = col(20, 22, 28, 0.58f);
    const SDL_FColor glass_press = col(45, 50, 62, 0.85f);

    // bases: circle pad, C-stick, d-pad cross (with pressed arms and arrows)
    for (const Control &c : controls) {
        if (c.kind == PAD) {
            const float cx = pad_x * d, cy = pad_y * d, r = pad_r * d;
            fill({cx - r, cy - r + 5 * S, 2 * r, 2 * r}, r, col(0, 0, 0, 0.28f));
            fill({cx - r, cy - r, 2 * r, 2 * r}, r, col(12, 14, 18, 0.48f));
            stroke({cx - r, cy - r, 2 * r, 2 * r}, r, 5 * S, col(0, 0, 0, 0.32f));
            stroke({cx - r, cy - r, 2 * r, 2 * r}, r, line, col(255, 255, 255, 0.14f));
            const float ir = r * (56.0f / 72.0f);
            stroke({cx - ir, cy - ir, 2 * ir, 2 * ir}, ir, std::max(1.0f, S), col(255, 255, 255, 0.10f));
        } else if (c.kind == CSTICK) {
            const float cx = cstick_x * d, cy = cstick_y * d, r = cstick_r * d;
            fill({cx - r, cy - r + 4 * S, 2 * r, 2 * r}, r, col(0, 0, 0, 0.26f));
            fill({cx - r, cy - r, 2 * r, 2 * r}, r, col(12, 14, 18, 0.48f));
            stroke({cx - r, cy - r, 2 * r, 2 * r}, r, 4 * S, col(0, 0, 0, 0.28f));
            stroke({cx - r, cy - r, 2 * r, 2 * r}, r, line, col(255, 255, 255, 0.14f));
        } else if (c.style == ST_DPAD && c.bit == BTN_UP) {
            const SDL_FRect B = to_px(dpad_box, d);
            const float k = B.w / 120.0f;
            auto R = [&](float x, float y, float w, float h) { return SDL_FRect{B.x + x * k, B.y + y * k, w * k, h * k}; };
            const SDL_FRect sh1 = R(4.5f, 42.5f, 111, 35), sh2 = R(42.5f, 4.5f, 35, 111);
            fill({sh1.x, sh1.y + 6 * S, sh1.w, sh1.h}, 2 * k, col(0, 0, 0, 0.36f));
            fill({sh2.x, sh2.y + 6 * S, sh2.w, sh2.h}, 2 * k, col(0, 0, 0, 0.36f));
            // border then body cross
            fill(R(4.5f, 42.5f, 111, 35), 2 * k, col(255, 255, 255, 0.18f));
            fill(R(42.5f, 4.5f, 35, 111), 2 * k, col(255, 255, 255, 0.18f));
            fill(R(6, 44, 108, 32), 2 * k, col(20, 22, 28, 0.62f));
            fill(R(44, 6, 32, 108), 2 * k, col(20, 22, 28, 0.62f));
            const struct { uint32_t bit; float x, y, w, h; } arms[4] = {
                {BTN_UP, 45, 7, 30, 37}, {BTN_DOWN, 45, 76, 30, 37}, {BTN_LEFT, 7, 45, 37, 30}, {BTN_RIGHT, 76, 45, 37, 30}};
            for (const auto &a : arms)
                if (held & a.bit) fill(R(a.x, a.y, a.w, a.h), 1 * k, col(255, 255, 255, 0.24f));
            const float ccx = B.x + 60 * k, ccy = B.y + 60 * k, cr = 11 * k;
            fill({ccx - cr, ccy - cr, 2 * cr, 2 * cr}, cr, col(0, 0, 0, 0.28f));
            stroke({ccx - cr, ccy - cr, 2 * cr, 2 * cr}, cr, std::max(1.0f, S), col(255, 255, 255, 0.08f));
            auto tri = [&](float ax, float ay, float bx, float by, float tx, float ty, bool on) {
                fill_tri({B.x + ax * k, B.y + ay * k}, {B.x + bx * k, B.y + by * k}, {B.x + tx * k, B.y + ty * k},
                         col(255, 255, 255, on ? 1.0f : 0.65f));
            };
            tri(60, 18, 66, 28, 54, 28, (held & BTN_UP) != 0);
            tri(60, 102, 54, 92, 66, 92, (held & BTN_DOWN) != 0);
            tri(18, 60, 28, 54, 28, 66, (held & BTN_LEFT) != 0);
            tri(102, 60, 92, 66, 92, 54, (held & BTN_RIGHT) != 0);
        }
    }

    // thumbs, nubs and buttons
    for (const Control &c : controls) {
        if (c.kind == PAD) {
            float vx = 0, vy = 0;
            if (pad_finger) pad_vector(*pad_finger, vx, vy);
            const float base = pad_r * d;
            const float cx = pad_x * d + vx * base * 0.68f, cy = pad_y * d + vy * base * 0.68f;
            const float tr = base * (32.0f / 72.0f);
            const bool active = pad_finger != nullptr;
            fill({cx - tr, cy - tr + 6 * S, 2 * tr, 2 * tr}, tr, col(0, 0, 0, 0.45f));
            gradient_circle(cx, cy, tr, cx - 0.30f * tr, cy - 0.40f * tr, col(110, 116, 128, 0.92f), col(34, 37, 44, 0.98f));
            if (active) stroke(expand({cx - tr, cy - tr, 2 * tr, 2 * tr}, 2 * S), tr + 2 * S, 3 * S, col(255, 255, 255, 0.18f));
            stroke({cx - tr, cy - tr, 2 * tr, 2 * tr}, tr, line, col(255, 255, 255, active ? 0.65f : 0.25f));
            const float inr = tr * 0.75f;
            stroke({cx - inr, cy - inr, 2 * inr, 2 * inr}, inr, std::max(1.0f, S), col(255, 255, 255, 0.15f));
            continue;
        }
        if (c.kind == CSTICK) {
            float vx = 0, vy = 0;
            if (cstick_finger) cstick_vector(*cstick_finger, vx, vy);
            const float maxd = (cstick_r * d * 2.0f) * 0.30f;
            const float cx = cstick_x * d + vx * maxd, cy = cstick_y * d + vy * maxd;
            const float nr = (20.0f / 35.0f) * cstick_r * d;
            const bool active = cstick_finger != nullptr;
            fill({cx - nr, cy - nr + 4 * S, 2 * nr, 2 * nr}, nr, col(0, 0, 0, 0.45f));
            gradient_circle(cx, cy, nr, cx - 0.36f * nr, cy - 0.44f * nr, col(168, 174, 184, 0.95f), col(68, 72, 80, 0.98f));
            if (active) stroke(expand({cx - nr, cy - nr, 2 * nr, 2 * nr}, 2 * S), nr + 2 * S, 3 * S, col(255, 255, 255, 0.25f));
            stroke({cx - nr, cy - nr, 2 * nr, 2 * nr}, nr, line, col(255, 255, 255, active ? 0.80f : 0.30f));
            const float inr = nr * (8.0f / 20.0f);
            stroke({cx - inr, cy - inr, 2 * inr, 2 * inr}, inr, std::max(1.0f, S), col(0, 0, 0, 0.22f));
            continue;
        }
        if (c.kind == BUTTON && c.style != ST_DPAD) {
            const bool on = (held & c.bit) != 0;
            const float press_s = c.style == ST_TRIGGER ? 0.93f : 0.92f;
            SDL_FRect r = to_px(c.r, d);
            const float rad = c.round ? r.w / 2 : std::min(c.corner * d, std::min(r.w, r.h) / 2);
            if (on) {
                const float cx = r.x + r.w / 2, cy = r.y + r.h / 2;
                const float w2 = r.w * press_s, h2 = r.h * press_s;
                r = {cx - w2 / 2, cy - h2 / 2, w2, h2};
            }
            const float sk = c.skew;
            SDL_FColor glow = col(255, 255, 255, 0.45f);
            SDL_FColor border_on = col(255, 255, 255, 0.48f);
            if (c.style == ST_GLASS) {
                if (c.bit == BTN_A) {
                    glow = col(239, 68, 68, 0.45f);
                    border_on = col(248, 113, 113, 0.85f);
                } else if (c.bit == BTN_B) {
                    glow = col(234, 179, 8, 0.45f);
                    border_on = col(250, 204, 21, 0.85f);
                } else if (c.bit == BTN_X) {
                    glow = col(59, 130, 246, 0.45f);
                    border_on = col(96, 165, 250, 0.85f);
                } else if (c.bit == BTN_Y) {
                    glow = col(34, 197, 94, 0.45f);
                    border_on = col(74, 222, 128, 0.85f);
                }
            }
            fill({r.x, r.y + 6 * S, r.w, r.h}, rad, col(0, 0, 0, 0.36f), sk);
            fill({r.x, r.y + 2 * S, r.w, r.h}, rad, col(0, 0, 0, 0.20f), sk);
            if (on && c.style == ST_GLASS) stroke(expand(r, 2 * S), rad + 2 * S, 3.5f * S, glow, sk);
            fill(r, rad, on ? glass_press : (c.style == ST_SYS ? col(20, 22, 28, 0.52f) : glass_bg), sk);
            if (on) {
                stroke(r, rad, line, border_on, sk);
            } else {
                stroke(r, rad, line, col(255, 255, 255, 0.16f), sk);
                // subtle top inner highlight
                const SDL_FRect hi = expand(r, -line * 2.0f);
                if (hi.w > 4 * S && hi.h > 4 * S)
                    stroke({hi.x, hi.y, hi.w, hi.h}, std::max(0.0f, rad - line * 2.0f), std::max(1.0f, 0.8f * S),
                           col(255, 255, 255, 0.07f), sk);
            }
            if (c.label) {
                const float alpha = (c.style == ST_TRIGGER && (c.bit == BTN_ZL || c.bit == BTN_ZR)) ? 0.88f : 0.95f;
                draw_label(r.x + r.w / 2, r.y + r.h / 2, c.label, c.text_px * S, c.text_col, alpha);
            }
            continue;
        }
        if (c.kind == SWAP || c.kind == MENU) {
            const bool on = c.kind == SWAP && swap_down;
            SDL_FRect r = to_px(c.r, d);
            const float rad = r.w / 2;
            fill({r.x, r.y + 4 * S, r.w, r.h}, rad, col(0, 0, 0, 0.30f));
            fill(r, rad, on ? glass_press : glass_bg);
            stroke(r, rad, line, col(255, 255, 255, on ? 0.48f : 0.16f));
            const float mx = r.x + r.w / 2, my = r.y + r.h / 2;
            if (c.kind == SWAP) {
                const float w = r.w * 0.42f, h = r.h * 0.26f;
                stroke({mx - w / 2, my - h - r.h * 0.03f, w, h}, std::max(1.5f * S, line), line, col(255, 255, 255, 0.8f));
                stroke({mx - w * 0.4f, my + r.h * 0.03f, w * 0.8f, h}, std::max(1.5f * S, line), line, col(255, 255, 255, 0.8f));
            } else {
                for (int i = -1; i <= 1; i++) {
                    const SDL_FRect bar{mx - r.w * 0.24f, my + i * r.h * 0.17f - line, r.w * 0.48f, 2 * line};
                    fill(bar, line, col(255, 255, 255, 0.8f));
                }
            }
        }
    }
    if (edit_active) {
        compute_edit_ui();
        const float us = edit_ui.us * d;
        for (int g = 0; g < G_COUNT; g++) {
            const SDL_FRect b = expand(to_px(group_box[g], d), 8 * us);
            const bool hot = edit_drag == 1 && edit_group == g;
            if (hot) fill(b, 12 * us, SDL_FColor{0.22f, 0.74f, 0.97f, 0.10f});
            dashed_box(b, 10 * us, 6 * us, 1.5f * us,
                       hot ? SDL_FColor{0.22f, 0.74f, 0.97f, 1.0f} : SDL_FColor{1, 1, 1, 0.6f});
        }
        const SDL_FRect p = to_px(edit_ui.panel, d);
        fill({p.x, p.y + 8 * us, p.w, p.h}, 14 * us, SDL_FColor{0, 0, 0, 0.45f});
        fill(p, 14 * us, SDL_FColor{0.035f, 0.035f, 0.043f, 0.94f});
        stroke(p, 14 * us, 1.5f * us, SDL_FColor{1, 1, 1, 0.15f});
        draw_label_left(p.x + 14 * us, p.y + 18 * us, "Editar Controles", 12 * us, SDL_Color{244, 244, 245, 255}, 1.0f);

        const SDL_Color dark_txt{9, 9, 11, 255}, light_txt{228, 228, 231, 255};
        // buttons
        SDL_FRect bc = to_px(edit_ui.btn_cancel, d), bs = to_px(edit_ui.btn_save, d), br = to_px(edit_ui.btn_reset, d);
        fill(bc, 7 * us, SDL_FColor{63 / 255.0f, 63 / 255.0f, 70 / 255.0f, 1});
        draw_label(bc.x + bc.w / 2, bc.y + bc.h / 2, "Cancelar", 9.5f * us, light_txt, 1.0f);
        fill(bs, 7 * us, SDL_FColor{0.055f, 0.647f, 0.914f, 1});
        draw_label(bs.x + bs.w / 2, bs.y + bs.h / 2, "Salvar", 10 * us, dark_txt, 1.0f);
        fill(br, 7 * us, SDL_FColor{39 / 255.0f, 39 / 255.0f, 42 / 255.0f, 1});
        draw_label(br.x + br.w / 2, br.y + br.h / 2, "Restaurar Padrão", 9.5f * us, light_txt, 1.0f);

        // sliders
        const SDL_FColor track_col{63 / 255.0f, 63 / 255.0f, 70 / 255.0f, 1}, fill_col{0.22f, 0.74f, 0.97f, 1},
                          knob_col{244 / 255.0f, 244 / 255.0f, 245 / 255.0f, 1};
        const SDL_Color label_col{212, 212, 216, 255}, val_col{244, 244, 245, 255};
        auto slider = [&](const SDL_FRect &sr, float t, const char *name, const char *val) {
            const SDL_FRect tr = to_px(sr, d);
            draw_label_left(p.x + 14 * us, tr.y + tr.h / 2, name, 10.5f * us, label_col, 1.0f);
            fill(tr, 3 * us, track_col);
            fill({tr.x, tr.y, tr.w * t, tr.h}, 3 * us, fill_col);
            const float kx = tr.x + tr.w * t, ky = tr.y + tr.h / 2, kr = 7 * us;
            fill({kx - kr, ky - kr + 1.5f * us, 2 * kr, 2 * kr}, kr, SDL_FColor{1, 1, 1, 0.25f});
            fill({kx - kr, ky - kr, 2 * kr, 2 * kr}, kr, knob_col);
            draw_label(p.x + 348 * us, tr.y + tr.h / 2, val, 10.5f * us, val_col, 1.0f);
        };
        const std::string op_val = std::to_string((int)std::lround(layout_cfg.opacity * 100)) + "%";
        slider(edit_ui.sl_op, (layout_cfg.opacity - 0.20f) / 0.80f, "Opacidade", op_val.c_str());
        const std::string sc_val = std::to_string((int)std::lround(layout_cfg.scale * 100)) + "%";
        slider(edit_ui.sl_sc, (layout_cfg.scale - 0.65f) / 0.75f, "Escala", sc_val.c_str());
        draw_label_left(p.x + 130 * us, p.y + 98 * us, "Arraste os controles para reposicionar", 9.5f * us,
                        SDL_Color{161, 161, 170, 255}, 1.0f);
    }
    if (hud_edit_active) {
        compute_edit_ui();
        const float us = edit_ui.us * d;
        const SDL_FRect b = expand(to_px(hud_map_box(), d), 6 * us);
        const bool hot = edit_drag == 1;
        if (hot) fill(b, 10 * us, SDL_FColor{0.22f, 0.74f, 0.97f, 0.14f});
        dashed_box(b, 10 * us, 6 * us, 1.8f * us,
                   hot ? SDL_FColor{0.22f, 0.74f, 0.97f, 1.0f} : SDL_FColor{0.22f, 0.74f, 0.97f, 0.85f});

        const SDL_FRect p = to_px(edit_ui.panel, d);
        fill({p.x, p.y + 8 * us, p.w, p.h}, 14 * us, SDL_FColor{0, 0, 0, 0.45f});
        fill(p, 14 * us, SDL_FColor{0.035f, 0.035f, 0.043f, 0.94f});
        stroke(p, 14 * us, 1.5f * us, SDL_FColor{1, 1, 1, 0.15f});
        draw_label_left(p.x + 14 * us, p.y + 18 * us, "Editar HUD (Mapa)", 12 * us, SDL_Color{244, 244, 245, 255}, 1.0f);

        const SDL_Color dark_txt{9, 9, 11, 255}, light_txt{228, 228, 231, 255};
        SDL_FRect bc = to_px(edit_ui.btn_cancel, d), bs = to_px(edit_ui.btn_save, d), br = to_px(edit_ui.btn_reset, d);
        fill(bc, 7 * us, SDL_FColor{63 / 255.0f, 63 / 255.0f, 70 / 255.0f, 1});
        draw_label(bc.x + bc.w / 2, bc.y + bc.h / 2, "Cancelar", 9.5f * us, light_txt, 1.0f);
        fill(bs, 7 * us, SDL_FColor{0.055f, 0.647f, 0.914f, 1});
        draw_label(bs.x + bs.w / 2, bs.y + bs.h / 2, "Salvar", 10 * us, dark_txt, 1.0f);
        fill(br, 7 * us, SDL_FColor{39 / 255.0f, 39 / 255.0f, 42 / 255.0f, 1});
        draw_label(br.x + br.w / 2, br.y + br.h / 2, "Restaurar Padrão", 9.5f * us, light_txt, 1.0f);

        const SDL_FColor track_col{63 / 255.0f, 63 / 255.0f, 70 / 255.0f, 1}, fill_col{0.22f, 0.74f, 0.97f, 1},
                          knob_col{244 / 255.0f, 244 / 255.0f, 245 / 255.0f, 1};
        const SDL_Color label_col{212, 212, 216, 255}, val_col{244, 244, 245, 255};
        auto slider = [&](const SDL_FRect &sr, float t, const char *name, const char *val) {
            const SDL_FRect tr = to_px(sr, d);
            draw_label_left(p.x + 14 * us, tr.y + tr.h / 2, name, 10.5f * us, label_col, 1.0f);
            fill(tr, 3 * us, track_col);
            fill({tr.x, tr.y, tr.w * t, tr.h}, 3 * us, fill_col);
            const float kx = tr.x + tr.w * t, ky = tr.y + tr.h / 2, kr = 7 * us;
            fill({kx - kr, ky - kr + 1.5f * us, 2 * kr, 2 * kr}, kr, SDL_FColor{1, 1, 1, 0.25f});
            fill({kx - kr, ky - kr, 2 * kr, 2 * kr}, kr, knob_col);
            draw_label(p.x + 348 * us, tr.y + tr.h / 2, val, 10.5f * us, val_col, 1.0f);
        };
        const std::string op_val = std::to_string(g_settings.map_opacity) + "%";
        slider(edit_ui.sl_op, (g_settings.map_opacity - 10) / 90.0f, "Opacidade", op_val.c_str());
        const std::string sz_val = std::to_string(g_settings.map_size) + "%";
        slider(edit_ui.sl_sc, (g_settings.map_size - 40) / 210.0f, "Tamanho", sz_val.c_str());
        draw_label_left(p.x + 130 * us, p.y + 98 * us, "Arraste o mapa para qualquer local", 9.5f * us,
                        SDL_Color{161, 161, 170, 255}, 1.0f);
    }
    SDL_SetRenderLogicalPresentation(ren, lw, lh, mode);
}

}  // namespace touch
