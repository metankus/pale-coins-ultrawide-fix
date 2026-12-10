#pragma once
#include <string>
#include <windows.h>

#define UW_VERSION "1.0.0"

struct Config {
    bool enabled = true;
    double hudPos = 0.5;    // [Ultrawide] Hud: 0 = center, 0.5 = between (default), 1 = edges (share of the way out)
    double hudAspect = 0;   // [Ultrawide] HudAspect: width of the HUD area at "edges" as an aspect ratio, 0 = whole screen
    bool log = true;
    bool logCalls = false;  // [Debug] LogCalls: log calls of display/camera/surface builtins
    bool debug = false;     // [Debug] Debug: test hotkeys + audit
    bool stats = false;     // [Debug] Stats: builtin call rates
    bool logHud = false;    // [Debug] LogHud: what each GUI object draws where
};
extern Config g_cfg;
const char* HudModeName();
std::string IniDebugString(const wchar_t* key);   // [Debug] key, "" if missing
void ConfigPoll();          // per frame: re-read Hud/HudAspect when the ini file changed

void UltrawideRegister();   // DllMain: add hooks
void UltrawideVerify(size_t nRequired);   // after RtInstall: hooks [0, nRequired) + context getters must all be there, else the mod stays off
void ReconRegister();       // [Debug] LogCalls / Stats

struct UwState {
    bool active = false;    // enabled and the window wider than 16:9
    bool wideRoom = false;  // active and a gameplay room (world widened)
    double T = 16.0 / 9.0;  // window aspect while active
    double winW = 0, winH = 0;
    int room = -1;
    unsigned roomSerial = 0;   // +1 on every room start (also a restart of the same room)
    char roomName[64] = "";
};
extern UwState g_uw;
