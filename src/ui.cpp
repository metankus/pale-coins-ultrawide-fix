// GUI layer (see ui.h).
//
// In wide rooms the game's GUI is mapped into the 16:9 middle of the window
// (display_set_gui_maximize, ultrawide.cpp). Here every draw call made in a Draw GUI event
// (not into a surface) is looked at:
// - full-width fills (fades, dimmers, cinematic bars, the time-stop screen copy) are widened
//   over the whole window;
// - gameplay HUD objects move out to the sides by [Ultrawide] Hud / HudAspect;
// - anything else (menus, dialogue, prompts) stays exactly where the original 16:9 put it;
//   draws that lie completely outside the 16:9 area (off-screen slide-ins, which the original
//   never shows) are skipped.
#include "ui.h"
#include "gmvm.h"
#include "log.h"
#include "ultrawide.h"
#include <windows.h>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

GuiState g_gui;

// [Debug] per-frame cost of the mod (tick + hooked GUI calls), avg/max every 600 frames.
static long long g_costSum = 0, g_costMax = 0, g_drawCost = 0;
static unsigned g_costFrames = 0;
double g_lastFrameCostMs = 0;
void UiFrameCost(long long t) {
    t += g_drawCost;
    g_drawCost = 0;
    g_lastFrameCostMs = QpcMs(t);
    g_costSum += t;
    if (t > g_costMax) g_costMax = t;
    if (++g_costFrames < 600) return;
    if (g_cfg.debug) LogLine("cost: mod avg %.4f ms, max %.4f ms per frame (600 frames)", QpcMs(g_costSum) / 600, QpcMs(g_costMax));
    g_costSum = g_costMax = 0; g_costFrames = 0;
}
// The game's own draw time inside the hook (CallOrig adds it to g_origTicks) is left out.
struct CostScope {
    long long t0, o0;
    CostScope() : t0(g_cfg.debug ? QpcNow() : 0), o0(g_origTicks) {}
    ~CostScope() { if (g_cfg.debug) g_drawCost += QpcNow() - t0 - (g_origTicks - o0); }
};

// ---------------------------------------------------------------------------------------
// Surface targets: draws into a surface are never touched.

static Hook *hSetTarget, *hSetTargetExt, *hResetTarget;
static int g_targetDepth = 0;

static void H_SetTarget(RValue* r, void* self, void* other, int argc, RValue* args) {
    CallOrig(hSetTarget, r, self, other, argc, args);
    g_targetDepth++;
}
static void H_SetTargetExt(RValue* r, void* self, void* other, int argc, RValue* args) {
    CallOrig(hSetTargetExt, r, self, other, argc, args);
    g_targetDepth++;
}
static void H_ResetTarget(RValue* r, void* self, void* other, int argc, RValue* args) {
    CallOrig(hResetTarget, r, self, other, argc, args);
    if (g_targetDepth > 0) g_targetDepth--;
}

// ---------------------------------------------------------------------------------------
// Assets

static Hook *hSprW, *hSprH, *hSprXo, *hSprYo, *hSprName, *hStrW, *hSurfW, *hSurfH, *hAppSurf;

struct SprInfo { double w = 0, h = 0, xo = 0, yo = 0; std::string name; };
static std::unordered_map<int, SprInfo> g_spr;

static const SprInfo& Spr(const RValue& sv) {
    int idx = (int)rv_num(sv);
    auto it = g_spr.find(idx);
    if (it != g_spr.end()) return it->second;
    SprInfo s;
    RValue a = sv;
    s.w = rv_num(CallBuiltinRV(hSprW, nullptr, 1, &a));
    s.h = rv_num(CallBuiltinRV(hSprH, nullptr, 1, &a));
    s.xo = rv_num(CallBuiltinRV(hSprXo, nullptr, 1, &a));
    s.yo = rv_num(CallBuiltinRV(hSprYo, nullptr, 1, &a));
    RValue n = CallBuiltinRV(hSprName, nullptr, 1, &a);
    s.name = (rv_kind(n) == VALUE_STRING && n.rstr && n.rstr->str) ? n.rstr->str : "?";
    return g_spr[idx] = s;
}

static double SurfW(const RValue& sv) { RValue a = sv; return rv_num(CallBuiltinRV(hSurfW, nullptr, 1, &a)); }
static double SurfH(const RValue& sv) { RValue a = sv; return rv_num(CallBuiltinRV(hSurfH, nullptr, 1, &a)); }

static Hook* hHalign;
static int g_halign = 0;   // fa_left 0, fa_center 1, fa_right 2
static void H_SetHalign(RValue* r, void* self, void* other, int argc, RValue* args) {
    CallOrig(hHalign, r, self, other, argc, args);
    if (argc >= 1) g_halign = (int)rv_num(args[0]);
}

static double TextW(const RValue& s) {
    RValue a = s;
    return rv_num(CallBuiltinRV(hStrW, nullptr, 1, &a));
}

// ---------------------------------------------------------------------------------------
// Which GUI objects are the gameplay HUD

// KEEP: 16:9 as the original (draws fully outside it skipped); LEFT/RIGHT: HUD moved out;
// SIDES: each draw by its side; FREE: world-anchored GUI (prompts over world objects), never
// skipped; VIEW: drawn in view coordinates of the wide camera (obj_controller_camera's black
// bars beside narrow rooms) -> moved to the window.
enum Policy : signed char { POL_UNKNOWN = -1, POL_KEEP = 0, POL_LEFT, POL_RIGHT, POL_SIDES, POL_FREE, POL_VIEW };
static std::vector<signed char> g_pol;

static const struct { const char* name; Policy pol; } kPolicies[] = {
    { "obj_controller_hud", POL_LEFT },               // status bars, weapon/skill slots (left)
    { "obj_controller_hud_input_helper", POL_RIGHT }, // button hints (bottom right)
    { "obj_ui_notifications", POL_RIGHT },            // item pick-ups (right edge)
    { "obj_controller_interactions", POL_FREE },      // prompts over world objects
    { "obj_controller_camera", POL_VIEW },            // bars beside narrow rooms
};

static Policy PolicyOf(int obj) {
    if (obj < 0) return POL_KEEP;
    if ((size_t)obj >= g_pol.size()) g_pol.resize(obj + 64, POL_UNKNOWN);
    signed char& p = g_pol[obj];
    if (p == POL_UNKNOWN) {
        const char* n = ObjName(obj);
        p = POL_KEEP;
        for (auto& e : kPolicies) if (!strcmp(n, e.name)) p = e.pol;
    }
    return (Policy)p;
}

bool IsViewSpaceObject(int obj) { return PolicyOf(obj) == POL_VIEW; }

// How far the HUD moves out (GUI units).
static double HudShift() {
    double m = g_gui.margin;
    if (g_cfg.hudAspect > 0) {
        double lim = (g_gui.h * g_cfg.hudAspect - g_gui.w) / 2;
        if (lim < m) m = lim > 0 ? lim : 0;
    }
    return m * g_cfg.hudPos;
}

// ---------------------------------------------------------------------------------------
// [Debug] LogHud: every distinct (object, event, function, x range) once per room.

static std::unordered_set<std::string> g_hudSeen;
static int g_hudRoom = -999;
static unsigned g_hudLines = 0;

static void HudLog(void* self, const char* fn, double l, double r, const char* what, const char* action) {
    if (!g_cfg.logHud) return;
    if (g_uw.room != g_hudRoom) { g_hudRoom = g_uw.room; g_hudSeen.clear(); }
    std::string w = what;
    for (char& ch : w) if (ch >= '0' && ch <= '9') ch = '#';   // changing numbers in texts (FPS, timers) log once
    char key[256];
    snprintf(key, sizeof key, "%s|%s|%.0f|%.0f|%s|%s", CallerTag(self), fn, l, r, w.c_str(), action);
    if (!g_hudSeen.insert(key).second) return;
    if (++g_hudLines > 20000) return;
    LogLine("hud %-44s %-24s x %7.1f..%-7.1f %s%s%s", CallerTag(self), fn, l, r, what, *action ? "  -> " : "", action);
}

// ---------------------------------------------------------------------------------------
// The decision for one draw

struct Ctx {
    bool gui = false;      // a Draw GUI draw onto the screen in a wide room
    Policy pol = POL_KEEP;
    void* self = nullptr;
};

static Ctx GuiDraw(void* self) {
    Ctx c;
    if (!g_gui.on || g_targetDepth > 0 || CurEventType() != 8) return c;
    int en = CurEventNumber();
    if (en != 64 && en != 74 && en != 75) return c;
    c.gui = true;
    c.self = self;
    c.pol = PolicyOf(ObjIndexOf(self));
    return c;
}

static inline bool FullWidth(double l, double r) { return l <= 1 && r >= g_gui.w - 1; }
static inline bool Outside(double l, double r) { return r <= 0 || l >= g_gui.w; }

// x offset for a HUD draw over [l, r].
static double HudDx(const Ctx& c, double l, double r) {
    double s = HudShift();
    if (s == 0) return 0;
    switch (c.pol) {
    case POL_LEFT: return -s;
    case POL_RIGHT: return s;
    case POL_SIDES: { double mid = g_gui.w / 2; return r <= mid ? -s : l >= mid ? s : 0; }
    default: return 0;
    }
}

enum Act { ACT_NONE, ACT_SHIFT, ACT_WIDEN, ACT_SKIP, ACT_CLIP };
struct Decision { Act act = ACT_NONE; double dx = 0; bool view = false; };

// fill: the draw may be widened when it covers the whole 16:9 width.
static Decision Decide(const Ctx& c, double l, double r, bool fill) {
    Decision d;
    if (!c.gui) return d;
    if (c.pol == POL_VIEW) { d.act = ACT_SHIFT; d.dx = -g_gui.margin; d.view = true; return d; }
    if (c.pol == POL_FREE) return d;
    if (fill && FullWidth(l, r)) { d.act = ACT_WIDEN; return d; }
    if (c.pol != POL_KEEP) {
        d.dx = HudDx(c, l, r);
        if (d.dx != 0) d.act = ACT_SHIFT;
        return d;
    }
    // Menu art partly outside 16:9 (slide-in animations, e.g. the equipment cells at x -8 for a
    // few frames): vanilla's screen edge cuts it, so it is cut at the 16:9 area's edge (scissor).
    if (Outside(l, r)) d.act = ACT_SKIP;
    else if (l < -0.5 || r > g_gui.w + 0.5) d.act = ACT_CLIP;
    return d;
}

// gpu scissor = the 16:9 area of the window (back buffer pixels) around one draw call. The game
// itself never sets a scissor; the previous one (gpu_get_scissor struct) is put back after the draw.
// OFF in 1.0.0: the release is the build the user played (without the clip); the clip was never
// tested in game. For a later version: turn on, test the inventory slide-in (LogHud "-> clip").
static const bool kClipSlideIns = false;
static Hook *hScissorGet, *hScissorSet;
struct ClipScope {
    bool on = false;
    RValue saved;
    explicit ClipScope(bool clip) {
        if (!kClipSlideIns || !clip || !hScissorGet || !hScissorGet->orig || !hScissorSet || !hScissorSet->orig) return;
        saved = CallBuiltinRV(hScissorGet, nullptr, 0, nullptr);
        RValue a[4] = { rv_real(g_gui.offX), rv_real(0), rv_real(g_gui.w * g_gui.scale), rv_real(g_gui.h * g_gui.scale) };
        CallBuiltinRV(hScissorSet, nullptr, 4, a);
        on = true;
    }
    ~ClipScope() {
        if (!on) return;
        if (rv_kind(saved) == VALUE_OBJECT && saved.ptr) { CallBuiltinRV(hScissorSet, nullptr, 1, &saved); return; }
        RValue a[4] = { rv_real(0), rv_real(0), rv_real(g_uw.winW), rv_real(g_uw.winH) };
        CallBuiltinRV(hScissorSet, nullptr, 4, a);
    }
};

static const char* ActName(const Decision& d) {
    switch (d.act) {
    case ACT_SHIFT: return d.view ? "view" : d.dx < 0 ? "left" : "right";
    case ACT_WIDEN: return "widen";
    case ACT_SKIP: return "skip";
    case ACT_CLIP: return "clip";
    default: return "";
    }
}

// Copies args so a changed number never reaches the caller's values.
struct Args {
    RValue a[16];
    int n;
    Args(int argc, RValue* args) : n(argc < 16 ? argc : 16) { memcpy(a, args, sizeof(RValue) * n); }
    double num(int i) const { return i < n ? rv_num(a[i]) : 0; }
    void set(int i, double v) { if (i < n) rv_set_real(a[i], v); }
    void add(int i, double v) { if (i < n) rv_set_real(a[i], rv_num(a[i]) + v); }
};

// Widen a span [x, x + w] (as left + width) over the window.
static void WidenSpan(double& x, double& w) {
    double e = g_gui.margin + 1;
    x -= e; w += 2 * e;
}

// ---------------------------------------------------------------------------------------
// Draw hooks

static Hook *hRect, *hSpr, *hSprExt, *hSprStr, *hSprStrExt, *hSprPart, *hText, *hTextT, *hTextTC, *hTextExt;
static Hook *hLine, *hLineW, *hTri, *hPoint, *hSurf, *hSurfExt, *hSurfStr, *hGuiW, *hGuiH;

// draw_rectangle(x1, y1, x2, y2, outline)
static void H_Rect(RValue* r, void* self, void* other, int argc, RValue* args) {
    CostScope cs;
    Ctx c = GuiDraw(self);
    if (c.gui && argc >= 5) {
        Args a(argc, args);
        double x1 = a.num(0), x2 = a.num(2), l = x1 < x2 ? x1 : x2, rr = x1 < x2 ? x2 : x1;
        bool outline = a.num(4) != 0;
        Decision d = Decide(c, l, rr, !outline);
        HudLog(self, "draw_rectangle", l, rr, outline ? "outline" : "", ActName(d));
        if (d.act == ACT_SKIP) return;
        if (d.act == ACT_WIDEN) { double e = g_gui.margin + 1; if (x1 <= x2) { a.set(0, x1 - e); a.set(2, x2 + e); } else { a.set(2, x2 - e); a.set(0, x1 + e); } }
        else if (d.act == ACT_SHIFT) { a.add(0, d.dx); a.add(2, d.dx); }
        { ClipScope clip(d.act == ACT_CLIP); CallOrig(hRect, r, self, other, argc, a.a); }
        return;
    }
    CallOrig(hRect, r, self, other, argc, args);
}

// Sprite x range for a draw at x with x scale xs.
static void SprSpan(const SprInfo& s, double x, double xs, double& l, double& r) {
    double x0 = x - s.xo * xs, x1 = x0 + s.w * xs;
    l = x0 < x1 ? x0 : x1; r = x0 < x1 ? x1 : x0;
}

// A sprite drawn over the whole width that is a fill (small sprite stretched) - never 16:9 art.
static bool SprFill(const SprInfo& s) { return s.w > 0 && s.w <= 64; }

// draw_sprite(spr, sub, x, y)
static void H_Spr(RValue* r, void* self, void* other, int argc, RValue* args) {
    CostScope cs;
    Ctx c = GuiDraw(self);
    if (c.gui && argc >= 4) {
        Args a(argc, args);
        const SprInfo& s = Spr(a.a[0]);
        double l, rr; SprSpan(s, a.num(2), 1, l, rr);
        Decision d = Decide(c, l, rr, false);
        HudLog(self, "draw_sprite", l, rr, s.name.c_str(), ActName(d));
        if (d.act == ACT_SKIP) return;
        if (d.act == ACT_SHIFT) a.add(2, d.dx);
        { ClipScope clip(d.act == ACT_CLIP); CallOrig(hSpr, r, self, other, argc, a.a); }
        return;
    }
    CallOrig(hSpr, r, self, other, argc, args);
}

// draw_sprite_ext(spr, sub, x, y, xs, ys, rot, col, alpha)
static void H_SprExt(RValue* r, void* self, void* other, int argc, RValue* args) {
    CostScope cs;
    Ctx c = GuiDraw(self);
    if (c.gui && argc >= 9) {
        Args a(argc, args);
        const SprInfo& s = Spr(a.a[0]);
        double xs = a.num(4), l, rr; SprSpan(s, a.num(2), xs, l, rr);
        bool rot = a.num(6) != 0;
        Decision d = Decide(c, l, rr, !rot && SprFill(s));
        HudLog(self, "draw_sprite_ext", l, rr, s.name.c_str(), ActName(d));
        if (d.act == ACT_SKIP) return;
        if (d.act == ACT_WIDEN) {
            double cx = (l + rr) / 2, w = rr - l, k = w > 0 ? (w + 2 * g_gui.margin + 2) / w : 1;
            a.set(2, cx + (a.num(2) - cx) * k);
            a.set(4, xs * k);
        } else if (d.act == ACT_SHIFT) a.add(2, d.dx);
        { ClipScope clip(d.act == ACT_CLIP); CallOrig(hSprExt, r, self, other, argc, a.a); }
        return;
    }
    CallOrig(hSprExt, r, self, other, argc, args);
}

// draw_sprite_stretched(spr, sub, x, y, w, h) / _ext(..., col, alpha)
static void SprStretched(Hook* h, const char* fn, RValue* r, void* self, void* other, int argc, RValue* args) {
    CostScope cs;
    Ctx c = GuiDraw(self);
    if (c.gui && argc >= 6) {
        Args a(argc, args);
        const SprInfo& s = Spr(a.a[0]);
        double x = a.num(2), w = a.num(4);
        double l = w >= 0 ? x : x + w, rr = w >= 0 ? x + w : x;
        Decision d = Decide(c, l, rr, SprFill(s));
        HudLog(self, fn, l, rr, s.name.c_str(), ActName(d));
        if (d.act == ACT_SKIP) return;
        if (d.act == ACT_WIDEN) { WidenSpan(x, w); a.set(2, x); a.set(4, w); }
        else if (d.act == ACT_SHIFT) a.add(2, d.dx);
        { ClipScope clip(d.act == ACT_CLIP); CallOrig(h, r, self, other, argc, a.a); }
        return;
    }
    CallOrig(h, r, self, other, argc, args);
}
static void H_SprStr(RValue* r, void* self, void* other, int argc, RValue* args) { SprStretched(hSprStr, "draw_sprite_stretched", r, self, other, argc, args); }
static void H_SprStrExt(RValue* r, void* self, void* other, int argc, RValue* args) { SprStretched(hSprStrExt, "draw_sprite_stretched_ext", r, self, other, argc, args); }

// draw_sprite_part(spr, sub, left, top, w, h, x, y)
static void H_SprPart(RValue* r, void* self, void* other, int argc, RValue* args) {
    CostScope cs;
    Ctx c = GuiDraw(self);
    if (c.gui && argc >= 8) {
        Args a(argc, args);
        const SprInfo& s = Spr(a.a[0]);
        double l = a.num(6), rr = l + a.num(4);
        Decision d = Decide(c, l, rr, false);
        HudLog(self, "draw_sprite_part", l, rr, s.name.c_str(), ActName(d));
        if (d.act == ACT_SKIP) return;
        if (d.act == ACT_SHIFT) a.add(6, d.dx);
        { ClipScope clip(d.act == ACT_CLIP); CallOrig(hSprPart, r, self, other, argc, a.a); }
        return;
    }
    CallOrig(hSprPart, r, self, other, argc, args);
}

// Text: x is the anchor; the span depends on halign.
static void TextSpan(const RValue& str, double x, double xs, double maxW, double& l, double& r) {
    double w = TextW(str) * std::fabs(xs);
    if (maxW > 0 && w > maxW * std::fabs(xs)) w = maxW * std::fabs(xs);
    if (g_halign == 1) { l = x - w / 2; r = x + w / 2; }
    else if (g_halign == 2) { l = x - w; r = x; }
    else { l = x; r = x + w; }
}

static void TextDraw(Hook* h, const char* fn, int strArg, int xsArg, int maxWArg, RValue* r, void* self, void* other, int argc, RValue* args) {
    CostScope cs;
    Ctx c = GuiDraw(self);
    if (c.gui && argc > strArg) {
        Args a(argc, args);
        double l, rr;
        TextSpan(a.a[strArg], a.num(0), xsArg >= 0 ? a.num(xsArg) : 1, maxWArg >= 0 ? a.num(maxWArg) : 0, l, rr);
        Decision d = Decide(c, l, rr, false);
        if (g_cfg.logHud) {
            const RValue& sv = a.a[strArg];
            std::string t = rv_kind(sv) == VALUE_STRING && sv.rstr && sv.rstr->str ? std::string(sv.rstr->str, strnlen(sv.rstr->str, 24)) : FormatRV(sv);
            for (char& ch : t) if (ch == '\n' || ch == '\r') ch = ' ';
            HudLog(self, fn, l, rr, ("\"" + t + "\"").c_str(), ActName(d));
        }
        if (d.act == ACT_SKIP) return;
        if (d.act == ACT_SHIFT) a.add(0, d.dx);
        { ClipScope clip(d.act == ACT_CLIP); CallOrig(h, r, self, other, argc, a.a); }
        return;
    }
    CallOrig(h, r, self, other, argc, args);
}
// draw_text(x, y, s)
static void H_Text(RValue* r, void* self, void* other, int argc, RValue* args) { TextDraw(hText, "draw_text", 2, -1, -1, r, self, other, argc, args); }
// draw_text_transformed(x, y, s, xs, ys, angle)
static void H_TextT(RValue* r, void* self, void* other, int argc, RValue* args) { TextDraw(hTextT, "draw_text_transformed", 2, 3, -1, r, self, other, argc, args); }
// draw_text_transformed_colour(x, y, s, xs, ys, angle, c1, c2, c3, c4, alpha)
static void H_TextTC(RValue* r, void* self, void* other, int argc, RValue* args) { TextDraw(hTextTC, "draw_text_transformed_color", 2, 3, -1, r, self, other, argc, args); }
// draw_text_ext(x, y, s, sep, w)
static void H_TextExt(RValue* r, void* self, void* other, int argc, RValue* args) { TextDraw(hTextExt, "draw_text_ext", 2, -1, 4, r, self, other, argc, args); }

// Lines / triangles / points: shift with the HUD, skip when outside.
static void PointsDraw(Hook* h, const char* fn, int nPts, RValue* r, void* self, void* other, int argc, RValue* args) {
    CostScope cs;
    Ctx c = GuiDraw(self);
    if (c.gui && argc >= nPts * 2) {
        Args a(argc, args);
        double l = 1e18, rr = -1e18;
        for (int i = 0; i < nPts; i++) { double x = a.num(i * 2); if (x < l) l = x; if (x > rr) rr = x; }
        Decision d = Decide(c, l, rr, false);
        HudLog(self, fn, l, rr, "", ActName(d));
        if (d.act == ACT_SKIP) return;
        if (d.act == ACT_SHIFT) for (int i = 0; i < nPts; i++) a.add(i * 2, d.dx);
        { ClipScope clip(d.act == ACT_CLIP); CallOrig(h, r, self, other, argc, a.a); }
        return;
    }
    CallOrig(h, r, self, other, argc, args);
}
static void H_Line(RValue* r, void* self, void* other, int argc, RValue* args) { PointsDraw(hLine, "draw_line", 2, r, self, other, argc, args); }
static void H_LineW(RValue* r, void* self, void* other, int argc, RValue* args) { PointsDraw(hLineW, "draw_line_width", 2, r, self, other, argc, args); }
static void H_Tri(RValue* r, void* self, void* other, int argc, RValue* args) { PointsDraw(hTri, "draw_triangle", 3, r, self, other, argc, args); }
static void H_Point(RValue* r, void* self, void* other, int argc, RValue* args) { PointsDraw(hPoint, "draw_point", 1, r, self, other, argc, args); }

// A surface with the window's aspect (a copy of the application surface) may cover the window.
static bool ScreenAspect(double w, double h) {
    return w > 0 && h > 0 && g_uw.winH > 0 && std::fabs(w / h - g_uw.winW / g_uw.winH) < 0.01;
}

// draw_surface(id, x, y)
static void H_Surf(RValue* r, void* self, void* other, int argc, RValue* args) {
    CostScope cs;
    Ctx c = GuiDraw(self);
    if (c.gui && argc >= 3) {
        Args a(argc, args);
        double l = a.num(1), rr = l + SurfW(a.a[0]);
        Decision d = Decide(c, l, rr, false);
        HudLog(self, "draw_surface", l, rr, "", ActName(d));
        if (d.act == ACT_SKIP) return;
        if (d.act == ACT_SHIFT) a.add(1, d.dx);
        { ClipScope clip(d.act == ACT_CLIP); CallOrig(hSurf, r, self, other, argc, a.a); }
        return;
    }
    CallOrig(hSurf, r, self, other, argc, args);
}

// draw_surface_ext(id, x, y, xs, ys, rot, col, alpha)
static void H_SurfExt(RValue* r, void* self, void* other, int argc, RValue* args) {
    CostScope cs;
    Ctx c = GuiDraw(self);
    if (c.gui && argc >= 8) {
        Args a(argc, args);
        double sw = SurfW(a.a[0]), sh = SurfH(a.a[0]), xs = a.num(3);
        double x0 = a.num(1), x1 = x0 + sw * xs, l = x0 < x1 ? x0 : x1, rr = x0 < x1 ? x1 : x0;
        bool screen = a.num(5) == 0 && ScreenAspect(sw, sh);
        Decision d = Decide(c, l, rr, screen);
        char what[48]; snprintf(what, sizeof what, "surf %gx%g", sw, sh);
        HudLog(self, "draw_surface_ext", l, rr, what, ActName(d));
        if (d.act == ACT_SKIP) return;
        if (d.act == ACT_WIDEN) { double x = l, w = rr - l; WidenSpan(x, w); a.set(1, x); a.set(3, w / sw); }
        else if (d.act == ACT_SHIFT) a.add(1, d.dx);
        { ClipScope clip(d.act == ACT_CLIP); CallOrig(hSurfExt, r, self, other, argc, a.a); }
        return;
    }
    CallOrig(hSurfExt, r, self, other, argc, args);
}

// draw_surface_stretched(id, x, y, w, h)
static void H_SurfStr(RValue* r, void* self, void* other, int argc, RValue* args) {
    CostScope cs;
    Ctx c = GuiDraw(self);
    if (c.gui && argc >= 5) {
        Args a(argc, args);
        double sw = SurfW(a.a[0]), sh = SurfH(a.a[0]);
        double x = a.num(1), w = a.num(3), l = w >= 0 ? x : x + w, rr = w >= 0 ? x + w : x;
        Decision d = Decide(c, l, rr, ScreenAspect(sw, sh));
        char what[48]; snprintf(what, sizeof what, "surf %gx%g", sw, sh);
        HudLog(self, "draw_surface_stretched", l, rr, what, ActName(d));
        if (d.act == ACT_SKIP) return;
        if (d.act == ACT_WIDEN) { WidenSpan(x, w); a.set(1, x); a.set(3, w); }
        else if (d.act == ACT_SHIFT) a.add(1, d.dx);
        { ClipScope clip(d.act == ACT_CLIP); CallOrig(hSurfStr, r, self, other, argc, a.a); }
        return;
    }
    CallOrig(hSurfStr, r, self, other, argc, args);
}

// display_get_gui_width/height: the 16:9 GUI size (the runner answers the maximized size).
static void H_GuiW(RValue* r, void* self, void* other, int argc, RValue* args) {
    CallOrig(hGuiW, r, self, other, argc, args);
    if (g_gui.on) *r = rv_real(g_gui.w);
}
static void H_GuiH(RValue* r, void* self, void* other, int argc, RValue* args) {
    CallOrig(hGuiH, r, self, other, argc, args);
    if (g_gui.on) *r = rv_real(g_gui.h);
}

// Time stop (obj_fx_timestop Draw GUI): draws the application surface over the GUI with a
// shader that computes each pixel's GUI position as v_vTexcoord * gui_size and greys a ring
// around player_pos. The draw is widened over the window (H_SurfStr), so gui_size.x gets the
// widened width and player_pos.x the left margin.
static Hook *hShGetUniform, *hShSetUniformF, *hAssetUi;
static int g_objTimestop = -2;
static std::unordered_map<long long, int> g_tsUniform;   // handle -> 1 player_pos, 2 gui_size

static bool IsTimestop(void* self) {
    if (g_objTimestop == -2) {
        RValue a = RvStr("obj_fx_timestop");
        RValue r = CallBuiltinRV(hAssetUi, nullptr, 1, &a);
        g_objTimestop = (rv_is_number(r) || rv_kind(r) == VALUE_REF) ? (int)rv_num(r) : -1;
    }
    return g_objTimestop >= 0 && ObjIndexOf(self) == g_objTimestop;
}

static void H_ShGetUniform(RValue* r, void* self, void* other, int argc, RValue* args) {
    CallOrig(hShGetUniform, r, self, other, argc, args);
    if (argc >= 2 && rv_kind(args[1]) == VALUE_STRING && args[1].rstr && args[1].rstr->str && IsTimestop(self)) {
        const char* n = args[1].rstr->str;
        int k = !strcmp(n, "player_pos") ? 1 : !strcmp(n, "gui_size") ? 2 : 0;
        if (k) { g_tsUniform[(long long)rv_num(*r)] = k; LogLine("timestop uniform %s = %s", n, FormatRV(*r).c_str()); }
    }
}

static void H_ShSetUniformF(RValue* r, void* self, void* other, int argc, RValue* args) {
    if (g_gui.on && argc >= 2 && !g_tsUniform.empty() && g_targetDepth == 0 && IsTimestop(self)) {
        auto it = g_tsUniform.find((long long)rv_num(args[0]));
        if (it != g_tsUniform.end()) {
            Args a(argc, args);
            double e = g_gui.margin + 1;
            if (it->second == 1) a.add(1, e);           // player_pos.x: from the widened draw's left edge
            else a.add(1, 2 * e);                        // gui_size.x: the widened width
            CallOrig(hShSetUniformF, r, self, other, argc, a.a);
            return;
        }
    }
    CallOrig(hShSetUniformF, r, self, other, argc, args);
}

// [Debug] the game's debug output (its console prints lists such as teleport_to_map -l).
static Hook* hDebugMsg;
static void H_DebugMsg(RValue* r, void* self, void* other, int argc, RValue* args) {
    if (argc >= 1) {
        const RValue& v = args[0];
        if (rv_kind(v) == VALUE_STRING && v.rstr && v.rstr->str) LogLine("gml: %.400s", v.rstr->str);
        else LogLine("gml: %s", FormatRV(v).c_str());
    }
    CallOrig(hDebugMsg, r, self, other, argc, args);
}

// ---------------------------------------------------------------------------------------

void UiTick() {
    g_targetDepth = 0;   // a new frame starts with the screen as the target
}

void UiRegister() {
    hSprW = ResolveOnly("sprite_get_width");
    hSprH = ResolveOnly("sprite_get_height");
    hSprXo = ResolveOnly("sprite_get_xoffset");
    hSprYo = ResolveOnly("sprite_get_yoffset");
    hSprName = ResolveOnly("sprite_get_name");
    hStrW = ResolveOnly("string_width");
    hSurfW = ResolveOnly("surface_get_width");
    hSurfH = ResolveOnly("surface_get_height");

    hSetTarget = AddHook("surface_set_target", &H_SetTarget, LOG_FREQ);
    hSetTargetExt = AddHook("surface_set_target_ext", &H_SetTargetExt, LOG_FREQ);
    hResetTarget = AddHook("surface_reset_target", &H_ResetTarget, LOG_FREQ);
    hHalign = AddHook("draw_set_halign", &H_SetHalign);

    hRect = AddHook("draw_rectangle", &H_Rect);
    hSpr = AddHook("draw_sprite", &H_Spr);
    hSprExt = AddHook("draw_sprite_ext", &H_SprExt);
    hSprStr = AddHook("draw_sprite_stretched", &H_SprStr);
    hSprStrExt = AddHook("draw_sprite_stretched_ext", &H_SprStrExt);
    hSprPart = AddHook("draw_sprite_part", &H_SprPart);
    hText = AddHook("draw_text", &H_Text);
    hTextT = AddHook("draw_text_transformed", &H_TextT);
    hTextTC = AddHook("draw_text_transformed_color", &H_TextTC);
    hTextExt = AddHook("draw_text_ext", &H_TextExt);
    hLine = AddHook("draw_line", &H_Line);
    hLineW = AddHook("draw_line_width", &H_LineW);
    hTri = AddHook("draw_triangle", &H_Tri);
    hPoint = AddHook("draw_point", &H_Point);
    hSurf = AddHook("draw_surface", &H_Surf);
    hSurfExt = AddHook("draw_surface_ext", &H_SurfExt);
    hSurfStr = AddHook("draw_surface_stretched", &H_SurfStr);
    hScissorGet = ResolveOnly("gpu_get_scissor");
    hScissorSet = ResolveOnly("gpu_set_scissor");
    hGuiW = AddHook("display_get_gui_width", &H_GuiW, LOG_RARE);
    hGuiH = AddHook("display_get_gui_height", &H_GuiH, LOG_RARE);
    hAssetUi = ResolveOnly("asset_get_index");
    hShGetUniform = AddHook("shader_get_uniform", &H_ShGetUniform);
    hShSetUniformF = AddHook("shader_set_uniform_f", &H_ShSetUniformF);
    if (g_cfg.debug) hDebugMsg = AddHook("show_debug_message", &H_DebugMsg);
}
