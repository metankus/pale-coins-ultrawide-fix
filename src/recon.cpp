// Pale Coins ultrawide fix - [Debug] LogCalls / Stats: log-only hooks, call rates per caller.
#include "ultrawide.h"
#include "gmvm.h"
#include "log.h"
#include <windows.h>
#include <array>
#include <cstdio>
#include <cstring>
#include <utility>
#include <map>
#include <mutex>
#include <string>

// Generic logging handler wrapper with a room check (recon).
static Hook* g_recon[64];
static int g_reconN = 0;
static std::map<std::string, unsigned> g_callers;
static std::mutex g_callersMx;
static bool IsCallerStat(const char* n) {
    static const char* k[] = { "camera_get_view_width", "camera_get_view_height", "camera_get_view_x", "window_get_width", "surface_create", "draw_rectangle", "draw_sprite_stretched", "draw_surface_ext", "draw_surface", "device_mouse_x_to_gui", "draw_surface_stretched" };
    for (const char* x : k) if (!strcmp(x, n)) return true;
    return false;
}
// Called by CallOrig for every hooked builtin (Stats=1): count calls per caller object/event.
static void CountCaller(Hook* h, void* self) {
    if (!IsCallerStat(h->name)) return;
    std::string k = std::string(h->name) + " <- " + CallerTag(self);
    std::lock_guard<std::mutex> l(g_callersMx);
    g_callers[k]++;
}

template <int N> static void ReconThunk(RValue* r, void* self, void* other, int argc, RValue* args) {
    CallOrig(g_recon[N], r, self, other, argc, args);
}
template <int... I> static constexpr auto MakeRecon(std::integer_sequence<int, I...>) {
    return std::array<TRoutine, sizeof...(I)>{ { &ReconThunk<I>... } };
}

static void StatsThread() {
    for (;;) {
        Sleep(5000);
        std::string s;
        for (Hook* h : g_hooks) {
            unsigned c = h->frameCalls; h->frameCalls = 0;
            if (!c) continue;
            char b[96]; snprintf(b, sizeof b, " %s=%.1f/s", h->name, c / 5.0);
            s += b;
        }
        LogLine("rates:%s", s.c_str());
        std::lock_guard<std::mutex> l(g_callersMx);
        for (auto& kv : g_callers) LogLine("  caller %s: %u", kv.first.c_str(), kv.second);
        g_callers.clear();
    }
}

void ReconRegister() {
    static const auto thunks = MakeRecon(std::make_integer_sequence<int, 64>{});
    struct { const char* name; int lvl; } list[] = {
        { "camera_set_view_size", LOG_RARE }, { "camera_set_view_pos", LOG_FREQ }, { "camera_create_view", LOG_RARE },
        { "camera_create", LOG_RARE }, { "camera_get_view_width", LOG_FREQ }, { "camera_get_view_height", LOG_FREQ },
        { "camera_get_view_x", LOG_NOISY }, { "display_set_gui_size", LOG_RARE }, { "display_set_gui_maximize", LOG_RARE },
        { "surface_resize", LOG_RARE }, { "surface_create", LOG_RARE }, { "window_set_size", LOG_RARE },
        { "window_set_fullscreen", LOG_RARE }, { "window_set_rectangle", LOG_RARE }, { "window_center", LOG_RARE },
        { "window_get_width", LOG_NOISY }, { "window_get_height", LOG_NOISY }, { "room_goto", LOG_RARE },
        { "draw_surface_stretched", LOG_FREQ }, { "draw_surface_ext", LOG_FREQ }, { "draw_surface", LOG_FREQ },
        { "display_get_gui_width", LOG_FREQ }, { "display_get_gui_height", LOG_FREQ }, { "window_mouse_set", LOG_RARE },
        { "window_mouse_get_x", LOG_NOISY }, { "window_mouse_get_y", LOG_NOISY }, { "device_mouse_x_to_gui", LOG_NOISY },
        { "display_mouse_get_x", LOG_NOISY }, { "layer_set_fx", LOG_RARE }, { "sprite_create_from_surface", LOG_RARE },
        { "surface_copy", LOG_RARE }, { "draw_rectangle", LOG_NOISY }, { "draw_sprite_stretched", LOG_NOISY },
        { "draw_sprite_ext", LOG_NOISY }, { "draw_sprite", LOG_NOISY }, { "draw_text", LOG_NOISY },
        { "draw_set_alpha", LOG_NOISY }, { "gpu_set_scissor", LOG_RARE }, { "video_open", LOG_RARE },
        { "window_get_fullscreen", LOG_NOISY }, { "display_get_width", LOG_RARE }, { "display_get_height", LOG_RARE },
        { "instance_deactivate_object", LOG_NOISY }, { "instance_activate_object", LOG_NOISY }, { "screen_save", LOG_RARE },
        { "draw_text_transformed", LOG_NOISY }, { "draw_sprite_part", LOG_NOISY }, { "draw_sprite_tiled", LOG_NOISY },
        { "draw_rectangle_color", LOG_NOISY }, { "draw_rectangle_colour", LOG_NOISY }, { "draw_sprite_part_ext", LOG_NOISY },
        { "draw_text_ext", LOG_NOISY }, { "draw_text_ext_transformed", LOG_NOISY }, { "draw_line", LOG_NOISY },
        { "draw_text_color", LOG_NOISY }, { "draw_text_colour", LOG_NOISY }, { "draw_sprite_general", LOG_NOISY },
        { "draw_circle", LOG_NOISY }, { "draw_roundrect", LOG_NOISY }, { "view_set_camera", LOG_RARE },
        { "game_set_speed", LOG_RARE }, { "draw_self", LOG_NOISY },
    };
    for (auto& e : list) {
        if (g_reconN >= 64) break;
        Hook* h = AddHook(e.name, nullptr, e.lvl);
        if (h->handler) continue;   // the mod handles it (CallOrig logs it)
        g_recon[g_reconN] = h;
        h->handler = thunks[g_reconN++];
    }
    if (g_cfg.stats) g_callObserver = CountCaller;
    if (g_cfg.stats) CreateThread(nullptr, 0, [](LPVOID) -> DWORD { StatsThread(); return 0; }, nullptr, 0, nullptr);
}
