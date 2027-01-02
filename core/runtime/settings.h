// Per-game user settings (<save dir>/<title id>/settings.ini), changed from the in-game menu (runtime/menu.mm).
// Environment variables given at launch (GPU_MSAA, GPU_ANISO, ...) take precedence over the file.
#pragma once
#include <string>
#include <vector>

#include "platform.h"

#include "rt.h"

struct Settings {
    int gpu_backend = 0;    // 0 auto, 1 vk_native (Vulkan 1.3), 2 vulkan (legacy), 3 sw (applies at launch)
    int scale = 0;          // internal resolution: 0 auto (from the window), 1-4
#if defined(__ANDROID__)
    int msaa = 1;           // Adreno TBDR (GMEM): MSAA off by default so higher internal scale runs smoothly
    int aniso = 4;          // balanced anisotropy on mobile
#else
    int msaa = 4;           // samples per pixel: 1 (off), 2, 4, 8 (applies at launch)
    int aniso = 16;         // max anisotropy: 1 (off), 2, 4, 8, 16 (applies at launch)
#endif
#if defined(__ANDROID__)
    int layout = 1;         // Top screen only (single-screen fullscreen on Android)
#elif TARGET_OS_IOS
    int layout = 6;         // Fitted around the touch controls
#else
    int layout = 0;         // Stacked
#endif
    bool fullscreen = false;
    bool split = false;        // separate windows: the top screen in the main one, the bottom screen in a second
    bool fullscreen2 = false;  // the bottom screen's window
    int geom[4] = {}, geom2[4] = {};  // window positions and sizes (x, y, w, h; w 0: not saved yet)
    int speed = 100;        // game speed in percent of the 3DS's (VBlank and audio clocks)
    int volume = 100;       // percent
    bool show_fps = false;  // frame rate counter in the corner
    int aim_speed = 100;    // percent: aiming with the right stick and the mouse (games with an "aim" profile)
    s64 clock_offset = 0;   // seconds added to the Mac's clock for the 3DS clock
    bool auto_backup = true;  // copy the save into backups/ at each launch (the last 5 are kept)
    bool forgive_unsaved = true;  // clear the profile's "unsaved" marks at launch (no scolding after a crash)
    // single-screen layouts
#if defined(__ANDROID__)
    int pip = 0;              // single-screen top-only by default (use Swap or menu to view bottom screen)
#else
    int pip = 1;              // the other screen in a corner: 0 off, 1 while it changes, 2 always
#endif
    int pip_corner = 0;       // 0 top right, 1 top left, 2 bottom right, 3 bottom left
    int pip_x = -1, pip_y = -1;  // where it was dragged: its top left in thousandths of the window (-1: the corner)
    int pip_size = 38;        // its height in percent of the window's
    bool auto_focus = true;   // the game's profile picks the screen (e.g. the bottom one on world maps)
    int hud = 1;              // the profile's HUD over the top screen: 0 off, 1 when the bottom screen is hidden, 2 always
    int map_size = 100;       // the map HUD drawn over the top screen: width in percent of its default
    int map_opacity = 100;    // ...and its opacity in percent
    int map_x = -1;           // custom X position in 400x240 top-screen coords (-1: default top-right)
    int map_y = -1;           // custom Y position in 400x240 top-screen coords (-1: default top-right)
    int tex_filter = 0;       // texture upscaling (gpu::texture_filter_name)
    bool stack_items = true;   // stacks in the pockets, for games whose profile has them (runtime/stacks.cpp)
    bool free_camera = true;       // the right stick turns the camera, for games whose profile has it (freecam.cpp)
    bool camera_invert_y = false;  // ...pushed up, it looks down
    int fov = 0;                   // 0 = game default, 40..200 = vertical FOV target in degrees
    bool gfx_fog = true;           // 3D fog enabled (cFog / 0x0075b35c)
    int gfx_mip_bias = 0;          // Vulkan mipLodBias (-2..2)
    int gfx_brightness = 100;      // screen brightness % (50..150)
    bool gfx_vsync = true;         // SDL_SetRenderVSync
    // cheats (Resident Evil: Revelations)
    bool cheat_inf_ammo = false;
    bool cheat_no_reload = false;
    bool cheat_inf_health = false;
    bool cheat_god_mode = false;
    bool cheat_all_weapons = false;
    bool cheat_all_keys = false;
    bool cheat_inf_herbs = false;
    bool cheat_inf_grenades = false;
    bool cheat_inf_bp = false;
    bool cheat_inf_scanner = false;
    bool cheat_inf_oxygen = false;
    bool cheat_one_hit_kill = false;
};

extern Settings g_settings;

void settings_load();  // also exports the launch-time settings to the GPU backend's environment variables
void settings_save();

// Save management (the menu's Saves page): the game's save data is <save root>/savedata and extdata/.
struct SaveBackup {
    std::string name, path;  // name: "2026-10-27 19.42.03" (+ " auto" / " before restore" / " before delete")
    u64 bytes;
};
std::vector<SaveBackup> save_backups();  // newest first
bool save_exists();
std::string save_summary();               // "18 KB, written 27 Oct 19:04" or "no save yet"
bool save_backup_now(const std::string &suffix = "");
bool save_restore(const SaveBackup &b);   // backs up the current save first; the game must be restarted
bool save_delete_current();               // backs it up first; the game must be restarted
bool save_delete_backup(const SaveBackup &b);
void save_auto_backup();                  // at launch, if enabled
void save_forgive_unsaved();              // at launch, if enabled: clears the profile's "unsaved" marks
