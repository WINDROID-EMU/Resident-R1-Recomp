// Native minimap hook for Resident Evil: Revelations (000400000009ff00):
// intercepts uGUI::draw2D (0x704b00) to redirect uGUI_Map from the bottom screen (320x240)
// to the top screen (400x240) as a scaled miniature.
#pragma once

namespace minimap {

void init();

}  // namespace minimap
