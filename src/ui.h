// GUI layer: the game's GUI kept 16:9 in the middle of the window; full-width fills widened,
// HUD elements moved out.
#pragma once
#include <cstdint>

struct GuiState {
    bool on = false;        // GUI mapped into the 16:9 middle (wide room)
    double w = 512, h = 288;   // 16:9 GUI size (GUI units = world units)
    double scale = 1;       // window pixels per GUI unit
    double offX = 0;        // window pixels left of the 16:9 area
    double margin = 0;      // GUI units left/right of the 16:9 area
    double camW = 512;      // wide camera width
};
extern GuiState g_gui;

bool GuiContext(void* self);    // code running for the GUI (Draw GUI events, UI objects)
bool IsUiObject(int objIndex);
bool IsViewSpaceObject(int objIndex);   // its GUI draws use the wide camera's view coordinates
void UiRegister();
void UiTick();                  // per frame, from the xtend tick
void UiFrameCost(long long qpcTicks);
extern double g_lastFrameCostMs;   // mod time of the last frame (tick + hooked GUI draws), Debug only for draws
