// Native minimap overlay for Resident Evil: Revelations (000400000009ff00):
// tracks uGUI_Map visibility on the bottom screen (320x240) and composites it
// onto the top screen with exact 3DS map layout, player marker, size, and opacity.
#pragma once

struct SDL_FRect;
struct SDL_Renderer;
struct SDL_Texture;

namespace minimap {

void init();
bool is_active();
void draw(SDL_Renderer *r, SDL_Texture *bottom, const SDL_FRect &top_r);

}  // namespace minimap
