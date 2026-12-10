// Pale Coins ultrawide fix: Hor+ world, GUI kept 16:9 in the middle, HUD moved out.
//
// The game scales with the XTEND library (pixel mode): every Begin Step obj_xtend runs
// window_set_view_scale, which clamps the window aspect to ds_xtend.win.aspect_max (16:9),
// resizes the application surface, sets the camera to window/integer scale (512x288 at 1440p)
// and the GUI to the same size. The game lays out its UI with gui_width() = camera width.
//
// The mod:
// - raises aspect_max to the window aspect in gameplay rooms (obj_player exists): XTEND then
//   builds a wide application surface, camera and view port by itself (688x288 at 3440x1440);
// - keeps the GUI at the 16:9 size, mapped into the middle of the window
//   (display_set_gui_maximize), so menus look exactly like the original;
// - answers camera_get_view_width / _x with the 16:9 values to GUI code (Draw GUI events and
//   the game's UI objects), so UI layout and world-to-GUI positions stay right;
// - menu rooms (no player: title, character creation, intro, loading) stay 16:9 (pillarbox).
#include "ultrawide.h"
#include "gmvm.h"
#include "log.h"
#include "ui.h"
#include "debug.h"
#include <windows.h>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

static const double kAspect169 = 16.0 / 9.0;

UwState g_uw;
static Hook *hWinW, *hWinH, *hGuiSize, *hGuiMax, *hCamW, *hCamX, *hInstExists, *hAssetIndex;
static Hook *hGlobalGet, *hStructGet, *hStructSet, *hRoomGetName;
static TGetter g_getRoom = nullptr;
static int g_objXtend = -1, g_objPlayer = -1;
static int g_lastRoom = -999;
static double g_origAspectMax = 0;   // XTEND's value, read once
static bool g_touchedAspect = false;
static bool g_broken = false;        // a required part is missing (game update): the mod stays off
static int g_noGuiFrames = 0;        // wide room but XTEND has not resized the GUI (watchdog)

// ---------------------------------------------------------------------------------------
// Helpers

static int AssetIndex(const char* name) {
    RValue a = RvStr(name);
    RValue r = CallBuiltinRV(hAssetIndex, nullptr, 1, &a);
    return rv_is_number(r) || rv_kind(r) == VALUE_REF ? (int)rv_num(r) : -1;
}

static bool InstanceExists(int obj) {
    if (obj < 0) return false;
    RValue r = CallBuiltin(hInstExists, { (double)obj });
    return rv_num(r) != 0;
}

// ds_xtend.win (struct) or kind undefined.
static bool XtendWin(RValue& win) {
    RValue name = RvStr("ds_xtend");
    RValue ds = CallBuiltinRV(hGlobalGet, nullptr, 1, &name);
    if (rv_kind(ds) != VALUE_OBJECT || !ds.ptr) return false;
    RValue a[2] = { ds, RvStr("win") };
    win = CallBuiltinRV(hStructGet, nullptr, 2, a);
    return rv_kind(win) == VALUE_OBJECT && win.ptr;
}

static bool GetAspectMax(double& v) {
    RValue win;
    if (!XtendWin(win)) return false;
    RValue a[2] = { win, RvStr("aspect_max") };
    RValue r = CallBuiltinRV(hStructGet, nullptr, 2, a);
    if (!rv_is_number(r)) return false;
    v = rv_num(r);
    return true;
}

static bool SetAspectMax(double v) {
    RValue win;
    if (!XtendWin(win)) return false;
    RValue a[3] = { win, RvStr("aspect_max"), rv_real(v) };
    CallBuiltinRV(hStructSet, nullptr, 3, a);
    return true;
}

// A room_goto/room_restart to the SAME room (world maps share room assets such as
// rm_world_cell_48_48) does not change the room index: the call is noted and the next frame's
// tick logs the room start anyway (test scripts wait for "room -> " lines).
static Hook *hRoomGoto, *hRoomRestart, *hRoomNext, *hRoomPrev;
static unsigned g_tickFrame = 0, g_roomCallFrame = 0;
static bool g_roomCall = false;
static void NoteRoomCall() { g_roomCall = true; g_roomCallFrame = g_tickFrame; }
static void H_RoomGoto(RValue* r, void* self, void* other, int argc, RValue* args) { NoteRoomCall(); CallOrig(hRoomGoto, r, self, other, argc, args); }
static void H_RoomRestart(RValue* r, void* self, void* other, int argc, RValue* args) { NoteRoomCall(); CallOrig(hRoomRestart, r, self, other, argc, args); }
static void H_RoomNext(RValue* r, void* self, void* other, int argc, RValue* args) { NoteRoomCall(); CallOrig(hRoomNext, r, self, other, argc, args); }
static void H_RoomPrev(RValue* r, void* self, void* other, int argc, RValue* args) { NoteRoomCall(); CallOrig(hRoomPrev, r, self, other, argc, args); }

static void RoomCheck() {
    g_tickFrame++;
    if (!g_getRoom) return;
    RValue v = rv_real(-1);
    if (!g_getRoom(nullptr, INT_MIN, &v)) return;
    int room = (int)rv_num(v);
    bool restarted = g_roomCall && g_tickFrame > g_roomCallFrame;
    if (room == g_lastRoom && !restarted) return;
    g_roomCall = false;
    g_lastRoom = room;
    RValue n = CallBuiltin(hRoomGetName, { (double)room });
    const char* s = (rv_kind(n) == VALUE_STRING && n.rstr && n.rstr->str) ? n.rstr->str : "?";
    snprintf(g_uw.roomName, sizeof g_uw.roomName, "%s", s);
    g_uw.room = room;
    g_uw.roomSerial++;
    LogLine("room -> %d \"%s\"", room, s);
}

// UI objects lay out GUI positions from the camera size in any event (Create/Step too).
static std::vector<signed char> g_objUi;
bool IsUiObject(int idx) {
    if (idx < 0) return false;
    if ((size_t)idx >= g_objUi.size()) g_objUi.resize(idx + 64, -1);
    signed char& c = g_objUi[idx];
    if (c < 0) {
        const char* n = ObjName(idx);
        bool ui = !strncmp(n, "obj_ui_", 7) || !strncmp(n, "obj_controller_", 15);
        if (!strcmp(n, "obj_controller_camera") || !strcmp(n, "obj_controller_culling")) ui = false;
        c = ui ? 1 : 0;
    }
    return c == 1;
}

bool GuiContext(void* self) {
    int obj = ObjIndexOf(self);
    if (CurEventType() == 8) {
        int en = CurEventNumber();
        if (en == 64 || en == 74 || en == 75) return !IsViewSpaceObject(obj);
    }
    return IsUiObject(obj);
}

// ---------------------------------------------------------------------------------------
// Per frame (obj_xtend Begin Step reads the window size first)

static void Tick(void* self, double winW) {
    RValue hr = CallBuiltin(hWinH, {});
    double winH = rv_num(hr);
    g_uw.winW = winW; g_uw.winH = winH;
    double T = winH > 0 ? winW / winH : kAspect169;
    g_uw.active = g_cfg.enabled && !g_broken && !g_liveOff && winH > 0 && T > kAspect169 + 0.02;
    RoomCheck();
    ConfigPoll();
    UiTick();
    if (g_objPlayer < 0) g_objPlayer = AssetIndex("obj_player");
    bool wideRoom = g_uw.active && InstanceExists(g_objPlayer);
    if (wideRoom != g_uw.wideRoom) LogLine("world %s (window %gx%g, aspect %.4f)", wideRoom ? "wide" : "16:9", winW, winH, T);
    g_uw.wideRoom = wideRoom;
    g_uw.T = g_uw.active ? T : kAspect169;

    // XTEND answers a raised aspect_max in the same Begin Step (wide surface, view, then
    // display_set_gui_size -> 16:9 GUI mapping). If a game update changed that, the world would be
    // wide with an unmapped GUI: after 60 frames without the GUI step the mod switches itself off.
    if (wideRoom && g_touchedAspect && !g_gui.on) {
        if (++g_noGuiFrames == 60) {
            g_broken = true;
            LogLine("NOT active: the game did not resize its GUI for the wide view in 60 frames (game update?) - back to 16:9");
        }
    } else g_noGuiFrames = 0;

    if (g_origAspectMax == 0 && GetAspectMax(g_origAspectMax)) LogLine("xtend aspect_max %.6f", g_origAspectMax);
    if (g_origAspectMax <= 0) return;
    double want = wideRoom ? T + 0.0001 : g_origAspectMax;
    if (!wideRoom && !g_touchedAspect) return;
    double cur = 0;
    if (!GetAspectMax(cur) || std::fabs(cur - want) < 1e-9) return;
    if (SetAspectMax(want)) { g_touchedAspect = true; LogLine("xtend aspect_max -> %.6f", want); }
}

static void H_WindowGetWidth(RValue* r, void* self, void* other, int argc, RValue* args) {
    CallOrig(hWinW, r, self, other, argc, args);
    if (g_objXtend < 0) g_objXtend = AssetIndex("obj_xtend");
    if (self && ObjIndexOf(self) == g_objXtend) {
        long long t0 = QpcNow();
        Tick(self, rv_num(*r));
        UiFrameCost(QpcNow() - t0);
        DebugTick(self);   // test commands (Debug=1) run game scripts: outside the cost measurement
    }
}

// XTEND: display_set_gui_size(view w, view h) after every rescale.
static void H_DisplaySetGuiSize(RValue* r, void* self, void* other, int argc, RValue* args) {
    if (g_uw.wideRoom && argc >= 2 && g_uw.winH > 0) {
        double w = rv_num(args[0]), h = rv_num(args[1]);
        double g16 = std::floor(h * kAspect169 + 0.5);
        if (h > 0 && w > g16 + 1) {
            double scale = g_uw.winH / h;
            double offX = std::floor((g_uw.winW - g16 * scale) / 2 + 0.5);
            CallBuiltin(hGuiMax, { scale, scale, offX, 0 });
            g_gui.on = true; g_gui.w = g16; g_gui.h = h; g_gui.scale = scale; g_gui.offX = offX;
            g_gui.margin = (w - g16) / 2; g_gui.camW = w;
            LogLine("gui %gx%g -> 16:9 %gx%g at x %g, scale %g, margin %g", w, h, g16, h, offX, scale, g_gui.margin);
            if (r) *r = rv_real(0);
            return;
        }
    }
    if (g_gui.on) LogLine("gui back to %s", argc >= 2 ? FormatArgs(argc, args).c_str() : "?");
    g_gui.on = false;
    CallOrig(hGuiSize, r, self, other, argc, args);
}

static void H_CamGetViewWidth(RValue* r, void* self, void* other, int argc, RValue* args) {
    CallOrig(hCamW, r, self, other, argc, args);
    if (g_gui.on && rv_num(*r) > g_gui.w + 0.5 && GuiContext(self)) *r = rv_real(g_gui.w);
}

static void H_CamGetViewX(RValue* r, void* self, void* other, int argc, RValue* args) {
    CallOrig(hCamX, r, self, other, argc, args);
    if (g_gui.on && GuiContext(self)) *r = rv_real(rv_num(*r) + g_gui.margin);
}

void UltrawideVerify(size_t nRequired) {
    if (!g_cfg.enabled) return;
    std::string miss;
    for (size_t i = 0; i < nRequired && i < g_hooks.size(); i++)
        if (!g_hooks[i]->installed) { miss += ' '; miss += g_hooks[i]->name; }
    if (!RtContextOk()) miss += " (event/object getters)";
    if (miss.empty()) return;
    g_broken = true;
    LogLine("NOT active: missing%s - the game runs as without the mod", miss.c_str());
}

void UltrawideRegister() {
    g_getRoom = FindGetter("room");
    hRoomGetName = ResolveOnly("room_get_name");
    hWinH = ResolveOnly("window_get_height");
    hGuiMax = ResolveOnly("display_set_gui_maximize");
    hInstExists = ResolveOnly("instance_exists");
    hAssetIndex = ResolveOnly("asset_get_index");
    hGlobalGet = ResolveOnly("variable_global_get");
    hStructGet = ResolveOnly("variable_struct_get");
    hStructSet = ResolveOnly("variable_struct_set");
    hWinW = AddHook("window_get_width", &H_WindowGetWidth);
    hRoomGoto = AddHook("room_goto", &H_RoomGoto);
    hRoomRestart = AddHook("room_restart", &H_RoomRestart);
    hRoomNext = AddHook("room_goto_next", &H_RoomNext);
    hRoomPrev = AddHook("room_goto_previous", &H_RoomPrev);
    if (!g_cfg.enabled) return;   // Enabled=0: only the room log / debug commands (test scripts) through the same tick
    hGuiSize = AddHook("display_set_gui_size", &H_DisplaySetGuiSize, LOG_RARE);
    hCamW = AddHook("camera_get_view_width", &H_CamGetViewWidth, LOG_FREQ);
    hCamX = AddHook("camera_get_view_x", &H_CamGetViewX, LOG_NOISY);
    UiRegister();
}
