// Pale Coins ultrawide fix - version.dll proxy entry point.
#include "gmvm.h"
#include "log.h"
#include "ultrawide.h"
#include "debug.h"
#include <windows.h>
#include <cstdio>
#include <string>

void LoadRealVersionDll();

Config g_cfg;
static wchar_t g_gameDir[MAX_PATH];
static wchar_t g_iniPath[MAX_PATH];

std::string IniDebugString(const wchar_t* key) {
    wchar_t buf[2048];
    GetPrivateProfileStringW(L"Debug", key, L"", buf, 2048, g_iniPath);
    char out[2048];
    WideCharToMultiByte(CP_UTF8, 0, buf, -1, out, sizeof out, nullptr, nullptr);
    return out;
}

const char* HudModeName() { return g_cfg.hudPos >= 1 ? "edges" : g_cfg.hudPos > 0 ? "between" : "center"; }

static FILETIME g_iniTime;   // last write time of the ini (zero: no file)

static FILETIME IniWriteTime() {
    WIN32_FILE_ATTRIBUTE_DATA d;
    if (GetFileAttributesExW(g_iniPath, GetFileExInfoStandard, &d)) return d.ftLastWriteTime;
    return FILETIME{};
}

// Hud and HudAspect: read at start and again whenever the ini changes (ConfigPoll).
static void ReadHudConfig() {
    wchar_t buf[64];
    GetPrivateProfileStringW(L"Ultrawide", L"Hud", L"between", buf, 64, g_iniPath);
    if (_wcsicmp(buf, L"center") == 0 || _wcsicmp(buf, L"centre") == 0 || wcscmp(buf, L"0") == 0) g_cfg.hudPos = 0;
    else if (_wcsicmp(buf, L"edges") == 0 || _wcsicmp(buf, L"edge") == 0 || wcscmp(buf, L"1") == 0) g_cfg.hudPos = 1;
    else g_cfg.hudPos = 0.5;
    GetPrivateProfileStringW(L"Ultrawide", L"HudAspect", L"0", buf, 64, g_iniPath);
    double a = 0, b = 0;
    if (swscanf(buf, L"%lf:%lf", &a, &b) == 2 && b > 0) g_cfg.hudAspect = a / b;
    else if (swscanf(buf, L"%lf", &a) == 1 && a > 0) g_cfg.hudAspect = a;
    else g_cfg.hudAspect = 0;
}

static void ReadConfig() {
    lstrcpyW(g_iniPath, g_gameDir);
    lstrcatW(g_iniPath, L"ultrawide.ini");
    g_iniTime = IniWriteTime();
    g_cfg.enabled = GetPrivateProfileIntW(L"Ultrawide", L"Enabled", 1, g_iniPath) != 0;
    ReadHudConfig();
    g_cfg.log = GetPrivateProfileIntW(L"Debug", L"Log", 1, g_iniPath) != 0;
    g_cfg.logCalls = GetPrivateProfileIntW(L"Debug", L"LogCalls", 0, g_iniPath) != 0;
    g_cfg.debug = GetPrivateProfileIntW(L"Debug", L"Debug", 0, g_iniPath) != 0;
    g_cfg.stats = GetPrivateProfileIntW(L"Debug", L"Stats", 0, g_iniPath) != 0;
    g_cfg.logHud = GetPrivateProfileIntW(L"Debug", L"LogHud", 0, g_iniPath) != 0;
}

// Per frame from the tick: every 120 frames (2 s at 60 FPS) one file-attribute query; a changed
// ini re-reads Hud and HudAspect, so the HUD moves without a restart (Enabled/Log need one).
void ConfigPoll() {
    static unsigned n = 0;
    if (++n % 120) return;
    FILETIME t = IniWriteTime();
    if (CompareFileTime(&t, &g_iniTime) == 0) return;
    g_iniTime = t;
    double pos = g_cfg.hudPos, asp = g_cfg.hudAspect;
    ReadHudConfig();
    if (pos != g_cfg.hudPos || asp != g_cfg.hudAspect) LogLine("ini changed: hud=%s hudaspect=%g", HudModeName(), g_cfg.hudAspect);
}

static void Init() {
    GetModuleFileNameW(nullptr, g_gameDir, MAX_PATH);
    wchar_t* slash = wcsrchr(g_gameDir, L'\\');
    if (slash) slash[1] = 0;
    ReadConfig();
    if (g_cfg.log || g_cfg.logCalls || g_cfg.stats) {
        wchar_t logPath[MAX_PATH];
        lstrcpyW(logPath, g_gameDir);
        lstrcatW(logPath, L"ultrawide_log.txt");
        LogOpen(logPath);
    }
    LogLine("Pale Coins ultrawide fix v" UW_VERSION ", enabled=%d hud=%s debug=%d", g_cfg.enabled, HudModeName(), g_cfg.debug);
    std::string sim = IniDebugString(L"Simulate");
    if (!sim.empty()) { RtSimulateMissing(sim); LogLine("simulating missing builtins: %s", sim.c_str()); }
    if (!RtInit()) return;
    g_logCalls = g_cfg.logCalls;
    g_timeOrig = g_cfg.debug;
    UltrawideRegister();
    size_t nRequired = g_hooks.size();   // everything the mod itself needs; debug/recon hooks are optional
    DebugRegister(g_gameDir);
    if (g_cfg.logCalls || g_cfg.stats) ReconRegister();
    RtInstall();
    UltrawideVerify(nRequired);
}

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(inst);
        LoadRealVersionDll();
        Init();
    } else if (reason == DLL_PROCESS_DETACH) {
        LogClose();
    }
    return TRUE;
}
