// [Debug] Debug=1: test commands from a file, read in the per-frame tick (inside obj_xtend's
// Begin Step, so GML calls run in a normal game context).
//
// Test scripts write `ultrawide_cmd.txt` next to the game exe; the mod reads it (every 10
// frames), deletes it and runs each line, logging "cmd: ..." results:
//   map <map key> <x> <y> [room]   the game's own goto_map(key, {position:{pos_x,pos_y}}) (room tour);
//                           with the room name, maps of rooms missing in this game version are refused
//   god <0|1>               player invulnerable (tours: enemies would kill the player)
//   room <room name>        room_goto (non-world rooms)
//   live <0|1>              the mod on/off at runtime (A/B at the same spot; strict A/B = Enabled=0 restart)
//   hud <center|between|edges|0..1>   HUD position at runtime
//   hudaspect <w:h|0>       HUD area aspect at runtime
//   global <name> <number>  variable_global_set (show_hud, option_hud_style ...)
//   getglobal <name>        logs a global
//   spawn <object> [dx dy]  instance_create_depth next to the player (effects such as obj_fx_timestop)
//   near <object> [n [dx dy]]  moves the player next to instance n of an object (NPCs, shrines)
//   find <object>           number of instances + positions
//   setvar/getvar <object> <var> [number]   instance 0's variable (e.g. obj_fx_timestop fx_frames 600)
//   hp <n>                  player status.hp (0: death screen)
//   cam                     logs the camera (view 0) and GUI state
//   mark <text>             a marker line in the log
#include "debug.h"
#include "gmvm.h"
#include "log.h"
#include "ui.h"
#include "ultrawide.h"
#include <windows.h>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

static wchar_t g_cmdPath[MAX_PATH];
static Hook *hJsonParse, *hScriptExec, *hAssetIdx, *hRoomGoto, *hGlobalSet, *hGlobalGet, *hCamGetX, *hCamGetY, *hCamGetW, *hCamGetH, *hViewCam;
static unsigned g_frame = 0;
bool g_liveOff = false;
static void PerfFlush();

static int Asset(const char* name) {
    RValue a = RvStr(name);
    RValue r = CallBuiltinRV(hAssetIdx, nullptr, 1, &a);
    return (rv_is_number(r) || rv_kind(r) == VALUE_REF) ? (int)rv_num(r) : -1;
}

// Room asset index by name, or -1. asset_get_index also finds objects/sprites, so the index
// must name a room of the same name (room_goto with a bad index is a GML error dialog).
static Hook* hRoomName;
static int RoomIndex(const char* name) {
    int r = Asset(name);
    if (r < 0 || !hRoomName) return -1;
    RValue n = CallBuiltin(hRoomName, { (double)r });
    return (rv_kind(n) == VALUE_STRING && n.rstr && n.rstr->str && !strcmp(n.rstr->str, name)) ? r : -1;
}

// The world save also lists maps of rooms that later game versions removed (capital:
// rm_capital_cemetery, _market, ...); goto_map then calls room_goto(-1), an unhandled GML error
// (modal dialog, game stops). With the room name given, such maps are refused here.
static void CmdMap(void* self, const char* key, double x, double y, const char* room) {
    if (room && *room && RoomIndex(room) < 0) { LogLine("cmd: map %s skipped: no room %s", key, room); return; }
    int fn = Asset("goto_map");
    if (fn < 0) { LogLine("cmd: goto_map not found"); return; }
    char json[160];
    snprintf(json, sizeof json, "{\"position\":{\"pos_x\":%g,\"pos_y\":%g}}", x, y);
    RValue js = RvStr(json);
    RValue target = CallBuiltinRV(hJsonParse, self, 1, &js);
    if (rv_kind(target) != VALUE_OBJECT) { LogLine("cmd: json_parse failed"); return; }
    RValue a[3]; a[0] = rv_real(fn); a[1] = RvStr(key); a[2] = target;
    CallBuiltinRV(hScriptExec, self, 3, a);
    LogLine("cmd: map %s at %g,%g", key, x, y);
}

static void CmdRoom(const char* name) {
    int r = RoomIndex(name);
    if (r < 0) { LogLine("cmd: no room %s", name); return; }
    CallBuiltin(hRoomGoto, { (double)r });
    LogLine("cmd: room_goto %s (%d)", name, r);
}

static void CmdGlobal(const char* name, double v) {
    RValue a[2] = { RvStr(name), rv_real(v) };
    CallBuiltinRV(hGlobalSet, nullptr, 2, a);
    LogLine("cmd: global.%s = %g", name, v);
}

static void CmdGetGlobal(const char* name) {
    RValue a = RvStr(name);
    RValue r = CallBuiltinRV(hGlobalGet, nullptr, 1, &a);
    LogLine("cmd: global.%s = %s", name, FormatRV(r).c_str());
}

static void CmdCam() {
    double cam = hViewCam ? rv_num(CallBuiltin(hViewCam, { 0 })) : -1;   // XTEND uses view 0
    double x = rv_num(CallBuiltin(hCamGetX, { cam })), y = rv_num(CallBuiltin(hCamGetY, { cam }));
    double w = rv_num(CallBuiltin(hCamGetW, { cam })), h = rv_num(CallBuiltin(hCamGetH, { cam }));
    LogLine("cmd: cam %g at %g,%g size %gx%g; room %d \"%s\"; gui on=%d 16:9 %gx%g offX %g margin %g; window %gx%g active=%d wide=%d live_off=%d",
            cam, x, y, w, h, g_uw.room, g_uw.roomName, g_gui.on, g_gui.w, g_gui.h, g_gui.offX, g_gui.margin, g_uw.winW, g_uw.winH, g_uw.active, g_uw.wideRoom, g_liveOff);
}

// Instances and their variables.
static Hook *hInstFind, *hInstNumber, *hInstCreate, *hVarInstGet, *hVarInstSet, *hStructGetD, *hStructSetD;

static RValue InstFind(int obj, int n) {
    RValue a[2] = { rv_real(obj), rv_real(n) };
    return CallBuiltinRV(hInstFind, nullptr, 2, a);
}
static bool InstValid(const RValue& v) { return (rv_is_number(v) || rv_kind(v) == VALUE_REF) && rv_num(v) >= 0; }
static RValue InstGet(const RValue& inst, const char* var) {
    RValue a[2] = { inst, RvStr(var) };
    return CallBuiltinRV(hVarInstGet, nullptr, 2, a);
}
static void InstSet(const RValue& inst, const char* var, double v) {
    RValue a[3] = { inst, RvStr(var), rv_real(v) };
    CallBuiltinRV(hVarInstSet, nullptr, 3, a);
}
static bool Player(RValue& p) {
    int obj = Asset("obj_player");
    if (obj < 0) return false;
    p = InstFind(obj, 0);
    return InstValid(p);
}

// spawn <object> [dx dy [depth]]: instance_create_depth next to the player
static void CmdSpawn(void* self, const char* name, double dx, double dy, double depth) {
    int obj = Asset(name);
    RValue p;
    if (obj < 0 || !Player(p)) { LogLine("cmd: spawn %s: no object or no player", name); return; }
    double x = rv_num(InstGet(p, "x")) + dx, y = rv_num(InstGet(p, "y")) + dy;
    RValue a[4] = { rv_real(x), rv_real(y), rv_real(depth), rv_real(obj) };
    RValue r = CallBuiltinRV(hInstCreate, self, 4, a);
    LogLine("cmd: spawn %s at %g,%g depth %g -> %s", name, x, y, depth, FormatRV(r).c_str());
}

// near <object> [n [dx dy]]: moves the player next to instance n of an object
static void CmdNear(const char* name, int n, double dx, double dy) {
    int obj = Asset(name);
    RValue p;
    if (obj < 0 || !Player(p)) { LogLine("cmd: near %s: no object or no player", name); return; }
    RValue t = InstFind(obj, n);
    if (!InstValid(t)) { LogLine("cmd: near %s #%d: no instance", name, n); return; }
    double x = rv_num(InstGet(t, "x")) + dx, y = rv_num(InstGet(t, "y")) + dy;
    InstSet(p, "x", x); InstSet(p, "y", y);
    LogLine("cmd: near %s #%d -> player at %g,%g", name, n, x, y);
}

// find <object>: number of instances and the first positions
static void CmdFind(const char* name) {
    int obj = Asset(name);
    if (obj < 0) { LogLine("cmd: find %s: no object", name); return; }
    RValue a = rv_real(obj);
    int cnt = (int)rv_num(CallBuiltinRV(hInstNumber, nullptr, 1, &a));
    std::string s;
    for (int i = 0; i < cnt && i < 12; i++) {
        RValue t = InstFind(obj, i);
        char b[48]; snprintf(b, sizeof b, " (%g,%g)", rv_num(InstGet(t, "x")), rv_num(InstGet(t, "y")));
        s += b;
    }
    LogLine("cmd: find %s: %d%s", name, cnt, s.c_str());
}

// hp <n>: player status.hp (0 = death)
static void CmdHp(double v) {
    RValue p;
    if (!Player(p)) { LogLine("cmd: hp: no player"); return; }
    RValue st = InstGet(p, "status");
    if (rv_kind(st) != VALUE_OBJECT) { LogLine("cmd: hp: no status struct (%s)", FormatRV(st).c_str()); return; }
    RValue a[3] = { st, RvStr("hp"), rv_real(v) };
    CallBuiltinRV(hStructSetD, nullptr, 3, a);
    LogLine("cmd: hp = %g", v);
}

// god <0|1>: the player's status.invulnerable (the game's own set_player_invulnerability does
// the same); kept on every 10 frames while 1, because a room change can rebuild the player.
// Room tours: without it enemies in the visited maps kill the player (black death screen).
static bool g_god = false;
static void GodApply(bool log) {
    RValue p;
    if (!Player(p)) { if (log) LogLine("cmd: god: no player"); return; }
    RValue st = InstGet(p, "status");
    if (rv_kind(st) != VALUE_OBJECT) { if (log) LogLine("cmd: god: no status struct"); return; }
    RValue a[3] = { st, RvStr("invulnerable"), rv_real(g_god ? 1 : 0) };
    CallBuiltinRV(hStructSetD, nullptr, 3, a);
    if (log) LogLine("cmd: god %d", (int)g_god);
}

static double ParseHud(const char* s) {
    if (!_stricmp(s, "center")) return 0;
    if (!_stricmp(s, "edges")) return 1;
    if (!_stricmp(s, "between")) return 0.5;
    return atof(s);
}

static void RunLine(void* self, char* line) {
    char* p = line;
    while (*p == ' ' || *p == '\t') p++;
    size_t n = strlen(p);
    while (n && (p[n - 1] == '\r' || p[n - 1] == '\n' || p[n - 1] == ' ')) p[--n] = 0;
    if (!*p || *p == '#') return;
    char cmd[32] = "", a1[160] = "", a2[64] = "", a3[64] = "", a4[96] = "";
    sscanf(p, "%31s %159s %63s %63s %95s", cmd, a1, a2, a3, a4);
    if (!strcmp(cmd, "map")) CmdMap(self, a1, atof(a2), atof(a3), a4);
    else if (!strcmp(cmd, "room")) CmdRoom(a1);
    else if (!strcmp(cmd, "live")) { g_liveOff = atoi(a1) == 0; LogLine("cmd: live %s", g_liveOff ? "OFF (vanilla)" : "on"); }
    else if (!strcmp(cmd, "hud")) { g_cfg.hudPos = ParseHud(a1); LogLine("cmd: hud %g", g_cfg.hudPos); }
    else if (!strcmp(cmd, "hudaspect")) {
        double a = 0, b = 0;
        if (sscanf(a1, "%lf:%lf", &a, &b) == 2 && b > 0) g_cfg.hudAspect = a / b; else g_cfg.hudAspect = atof(a1);
        LogLine("cmd: hudaspect %g", g_cfg.hudAspect);
    }
    else if (!strcmp(cmd, "global")) CmdGlobal(a1, atof(a2));
    else if (!strcmp(cmd, "getglobal")) CmdGetGlobal(a1);
    else if (!strcmp(cmd, "spawn")) CmdSpawn(self, a1, atof(a2), atof(a3), -100);
    else if (!strcmp(cmd, "near")) { char a4[32] = "", a5[32] = ""; sscanf(p, "%*s %*s %*s %31s %31s", a4, a5); CmdNear(a1, atoi(a2), atof(a4), atof(a5)); }
    else if (!strcmp(cmd, "find")) CmdFind(a1);
    else if (!strcmp(cmd, "setvar")) {   // setvar <object> <var> <number>: instance 0 of the object
        int obj = Asset(a1);
        RValue t = obj >= 0 ? InstFind(obj, 0) : rv_real(-1);
        if (InstValid(t)) { InstSet(t, a2, atof(a3)); LogLine("cmd: %s.%s = %g", a1, a2, atof(a3)); }
        else LogLine("cmd: setvar %s: no instance", a1);
    }
    else if (!strcmp(cmd, "getvar")) {   // getvar <object> <var>
        int obj = Asset(a1);
        RValue t = obj >= 0 ? InstFind(obj, 0) : rv_real(-1);
        if (InstValid(t)) LogLine("cmd: %s.%s = %s", a1, a2, FormatRV(InstGet(t, a2)).c_str());
        else LogLine("cmd: getvar %s: no instance", a1);
    }
    else if (!strcmp(cmd, "hp")) CmdHp(atof(a1));
    else if (!strcmp(cmd, "god")) { g_god = atoi(a1) != 0; GodApply(true); }
    else if (!strcmp(cmd, "cam")) CmdCam();
    else if (!strcmp(cmd, "perf")) { PerfFlush(); LogLine("cmd: perf window restarted"); }
    else if (!strcmp(cmd, "mark")) LogLine("mark: %s", p + 5);
    else LogLine("cmd: unknown \"%s\"", p);
}

// Per-room performance: the game's fps_real (uncapped frame rate) and the mod's time per frame.
static TGetter g_getFpsReal = nullptr;
static int g_perfRoom = -999;
static char g_perfName[64] = "";
static double g_fpsSum = 0, g_fpsMin = 1e9, g_costSum = 0, g_costMax = 0;
static unsigned g_perfFrames = 0, g_perfSkip = 0;

static void PerfFlush() {
    if (g_perfFrames > 30)
        LogLine("perf: \"%s\" %u frames, fps_real avg %.0f min %.0f, mod avg %.4f ms max %.4f ms%s",
                g_perfName, g_perfFrames, g_fpsSum / g_perfFrames, g_fpsMin, g_costSum / g_perfFrames, g_costMax, g_liveOff ? " (live off)" : "");
    g_fpsSum = g_costSum = g_costMax = 0; g_fpsMin = 1e9; g_perfFrames = 0; g_perfSkip = 0;
}

static void PerfSample() {
    if ((int)g_uw.roomSerial != g_perfRoom) {
        PerfFlush();
        g_perfRoom = (int)g_uw.roomSerial;
        snprintf(g_perfName, sizeof g_perfName, "%s", g_uw.roomName);
        return;
    }
    RValue v = rv_real(0);
    if (!g_getFpsReal || !g_getFpsReal(nullptr, INT_MIN, &v)) return;
    double fps = rv_num(v);
    if (++g_perfSkip <= 20) return;   // the first frames after a room change are loading frames
    g_perfFrames++;
    g_fpsSum += fps; if (fps < g_fpsMin) g_fpsMin = fps;
    g_costSum += g_lastFrameCostMs; if (g_lastFrameCostMs > g_costMax) g_costMax = g_lastFrameCostMs;
}

void DebugTick(void* self) {
    if (!g_cfg.debug) return;
    PerfSample();
    if (++g_frame % 10) return;
    if (g_god) GodApply(false);
    if (GetFileAttributesW(g_cmdPath) == INVALID_FILE_ATTRIBUTES) return;
    FILE* f = _wfopen(g_cmdPath, L"rb");
    if (!f) return;
    std::vector<std::string> lines;
    char buf[512];
    while (fgets(buf, sizeof buf, f)) lines.push_back(buf);
    fclose(f);
    DeleteFileW(g_cmdPath);
    for (auto& l : lines) RunLine(self, &l[0]);
}

void DebugRegister(const wchar_t* gameDir) {
    if (!g_cfg.debug) return;
    lstrcpyW(g_cmdPath, gameDir);
    lstrcatW(g_cmdPath, L"ultrawide_cmd.txt");
    DeleteFileW(g_cmdPath);
    hJsonParse = ResolveOnly("json_parse");
    hScriptExec = ResolveOnly("script_execute");
    hAssetIdx = ResolveOnly("asset_get_index");
    hRoomGoto = ResolveOnly("room_goto");
    hRoomName = ResolveOnly("room_get_name");
    hGlobalSet = ResolveOnly("variable_global_set");
    hGlobalGet = ResolveOnly("variable_global_get");
    hCamGetX = ResolveOnly("camera_get_view_x");
    hCamGetY = ResolveOnly("camera_get_view_y");
    hCamGetW = ResolveOnly("camera_get_view_width");
    hCamGetH = ResolveOnly("camera_get_view_height");
    hViewCam = ResolveOnly("view_get_camera");
    g_getFpsReal = FindGetter("fps_real");
    hInstFind = ResolveOnly("instance_find");
    hInstNumber = ResolveOnly("instance_number");
    hInstCreate = ResolveOnly("instance_create_depth");
    hVarInstGet = ResolveOnly("variable_instance_get");
    hVarInstSet = ResolveOnly("variable_instance_set");
    hStructGetD = ResolveOnly("variable_struct_get");
    hStructSetD = ResolveOnly("variable_struct_set");
}
