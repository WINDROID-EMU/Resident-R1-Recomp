#pragma once

struct CPU;

namespace cheats {
void init();
void on_frame(CPU *c);
}  // namespace cheats

extern "C" void cheats_on_perspective(CPU *c);
extern "C" void cheats_on_fog(CPU *c);
