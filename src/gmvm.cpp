// GameMaker VM x64 runtime access (see gmvm.h).
#include "gmvm.h"
#include "log.h"
#include <windows.h>
#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <map>
#include <unordered_map>
#include <utility>

Module g_mod;
std::vector<Hook*> g_hooks;
bool g_logCalls = false;
void (*g_callObserver)(Hook* h, void* self) = nullptr;
bool g_timeOrig = false;
long long g_origTicks = 0;

static std::vector<std::string> g_simulate;
void RtSimulateMissing(const std::string& names) {
    size_t a = 0;
    while (a <= names.size()) {
        size_t b = names.find(',', a);
        if (b == std::string::npos) b = names.size();
        std::string n = names.substr(a, b - a);
        while (!n.empty() && n.front() == ' ') n.erase(0, 1);
        while (!n.empty() && n.back() == ' ') n.pop_back();
        if (!n.empty()) g_simulate.push_back(n);
        a = b + 1;
    }
}
static bool Simulated(const char* name) {
    for (auto& s : g_simulate) if (s == name) return true;
    return false;
}

struct RegSite {
    uint8_t* leaRdx;      // lea rdx,func (7 bytes), followed by lea rcx,"name" and call Add
    uint8_t* func;
    uint8_t* setterLea;   // lea r8,setter right before (variables), nullptr otherwise
    uint8_t* setter;
    uint8_t* call;        // call target
};
static std::unordered_multimap<std::string, RegSite> g_sites;
static uint8_t* const kInlineVar = (uint8_t*)1;   // RegSite.call of inlined variable registrations
static uint8_t* g_funcAdd = nullptr;
static uint8_t* g_varAdd = nullptr;

long long QpcNow() { LARGE_INTEGER t; QueryPerformanceCounter(&t); return t.QuadPart; }
double QpcMs(long long ticks) {
    static double f = 0;
    if (f == 0) { LARGE_INTEGER q; QueryPerformanceFrequency(&q); f = (double)q.QuadPart; }
    return ticks * 1000.0 / f;
}

// ---------------------------------------------------------------------------------------
// PE sections, registration index

static bool ReadSections() {
    uint8_t* base = (uint8_t*)GetModuleHandleW(nullptr);
    auto dos = (IMAGE_DOS_HEADER*)base;
    auto nt = (IMAGE_NT_HEADERS64*)(base + dos->e_lfanew);
    if (nt->FileHeader.Machine != IMAGE_FILE_MACHINE_AMD64) return false;
    auto sec = IMAGE_FIRST_SECTION(nt);
    g_mod.base = base;
    for (int i = 0; i < nt->FileHeader.NumberOfSections; i++, sec++) {
        char name[9] = {}; memcpy(name, sec->Name, 8);
        uint8_t* va = base + sec->VirtualAddress;
        size_t sz = sec->Misc.VirtualSize;
        if (!strcmp(name, ".text")) { g_mod.text = va; g_mod.textSize = sz; }
        else if (!strcmp(name, ".rdata")) { g_mod.rdata = va; g_mod.rdataSize = sz; }
        else if (!strcmp(name, ".data")) { g_mod.data = va; g_mod.dataSize = sz; }
    }
    return g_mod.text && g_mod.rdata && g_mod.data;
}

static bool IsIdent(const char* s) {
    int n = 0;
    for (; s[n]; n++) {
        char c = s[n];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '$')) return false;
        if (n > 100) return false;
    }
    return n > 0;
}

static uint8_t* Rip(uint8_t* insn, int len) { return insn + len + *(int32_t*)(insn + len - 4); }

// One pass over .text: lea rdx,X ; lea rcx,"name" ; call Y
static void IndexRegistrations() {
    uint8_t* t = g_mod.text;
    size_t n = g_mod.textSize;
    for (size_t i = 7; i + 19 <= n; i++) {
        if (t[i] != 0x48 || t[i + 1] != 0x8D || t[i + 2] != 0x15) continue;
        if (t[i + 7] != 0x48 || t[i + 8] != 0x8D || t[i + 9] != 0x0D || t[i + 14] != 0xE8) continue;
        uint8_t* nameP = Rip(t + i + 7, 7);
        if (!g_mod.InRData((uintptr_t)nameP)) continue;
        const char* name = (const char*)nameP;
        if (!IsIdent(name)) continue;
        RegSite s{};
        s.leaRdx = t + i;
        s.func = Rip(t + i, 7);
        s.call = Rip(t + i + 14, 5);
        if (!g_mod.InText((uintptr_t)s.func) || !g_mod.InText((uintptr_t)s.call)) continue;
        if (i >= 7 && t[i - 7] == 0x4C && t[i - 6] == 0x8D && t[i - 5] == 0x05) { s.setterLea = t + i - 7; s.setter = Rip(t + i - 7, 7); }
        g_sites.emplace(name, s);
    }
    // Inlined variable registrations (room, object_index, x, y ...):
    //   lea rcx,getter ; movsxd r8,[count] ; lea rdx,"name"
    for (size_t i = 0; i + 21 <= n; i++) {
        if (t[i] != 0x48 || t[i + 1] != 0x8D || t[i + 2] != 0x0D) continue;
        if (t[i + 7] != 0x4C || t[i + 8] != 0x63 || t[i + 9] != 0x05) continue;
        if (t[i + 14] != 0x48 || t[i + 15] != 0x8D || t[i + 16] != 0x15) continue;
        uint8_t* nameP = Rip(t + i + 14, 7);
        if (!g_mod.InRData((uintptr_t)nameP) || !IsIdent((const char*)nameP)) continue;
        RegSite s{};
        s.func = Rip(t + i, 7);
        s.call = kInlineVar;
        if (!g_mod.InText((uintptr_t)s.func)) continue;
        g_sites.emplace((const char*)nameP, s);
    }
}

static const RegSite* SiteFor(const char* name, uint8_t* add) {
    if (Simulated(name)) return nullptr;
    auto range = g_sites.equal_range(name);
    for (auto it = range.first; it != range.second; ++it) if (it->second.call == add) return &it->second;
    return nullptr;
}

// ---------------------------------------------------------------------------------------
// Code memory near the exe

uint8_t* AllocNearExe(size_t n) {
    static uint8_t* mem = nullptr; static size_t used = 0, cap = 0;
    n = (n + 15) & ~(size_t)15;
    if (!mem || used + n > cap) {
        SYSTEM_INFO si; GetSystemInfo(&si);
        uintptr_t gran = si.dwAllocationGranularity;
        uintptr_t lo = (uintptr_t)g_mod.base;
        uintptr_t start = ((uintptr_t)(mem ? mem + cap : g_mod.base) + 0x1000000 + gran - 1) & ~(gran - 1);
        uint8_t* got = nullptr;
        for (uintptr_t a = start; a < lo + 0x70000000 && !got; a += gran) {
            MEMORY_BASIC_INFORMATION mbi;
            if (!VirtualQuery((void*)a, &mbi, sizeof mbi)) break;
            if (mbi.State == MEM_FREE && mbi.RegionSize >= 0x10000)
                got = (uint8_t*)VirtualAlloc((void*)a, 0x10000, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
            else
                a = (((uintptr_t)mbi.BaseAddress + mbi.RegionSize + gran - 1) & ~(gran - 1)) - gran;
        }
        if (!got) return nullptr;
        mem = got; used = 0; cap = 0x10000;
    }
    uint8_t* r = mem + used;
    used += n;
    return r;
}

static void WriteCode(uint8_t* at, const void* src, size_t n) {
    DWORD old;
    VirtualProtect(at, n, PAGE_EXECUTE_READWRITE, &old);
    memcpy(at, src, n);
    VirtualProtect(at, n, old, &old);
    FlushInstructionCache(GetCurrentProcess(), at, n);
}

// ---------------------------------------------------------------------------------------
// Hooks

static Hook* g_genSlots[256];
template <int N> static void GenThunk(RValue* r, void* self, void* other, int argc, RValue* args) {
    CallOrig(g_genSlots[N], r, self, other, argc, args);
}
template <int... I> static constexpr auto MakeThunks(std::integer_sequence<int, I...>) {
    return std::array<TRoutine, sizeof...(I)>{ { &GenThunk<I>... } };
}
static const auto g_genThunks = MakeThunks(std::make_integer_sequence<int, 256>{});

Hook* AddHook(const char* name, TRoutine handler, int logLevel) {
    for (Hook* h : g_hooks) if (!strcmp(h->name, name)) {
        if (handler) { h->handler = handler; h->redirect = true; }
        if (logLevel > h->logLevel) { h->logLevel = logLevel; h->redirect = true; }
        return h;
    }
    Hook* h = new Hook();
    h->name = name; h->handler = handler; h->logLevel = logLevel;
    g_hooks.push_back(h);
    return h;
}

Hook* ResolveOnly(const char* name) {
    Hook* h = AddHook(name, nullptr, LOG_NONE);
    if (!h->handler && h->logLevel == LOG_NONE) h->redirect = false;
    return h;
}

bool RtInstall() {
    int ok = 0, slot = 0;
    for (Hook* h : g_hooks) {
        const RegSite* s = SiteFor(h->name, g_funcAdd);
        if (!s) { LogLine("NOT hooked: %s (registration not found%s)", h->name, Simulated(h->name) ? ", simulated" : ""); continue; }
        h->orig = (TRoutine)s->func;
        if (!h->redirect) { h->installed = true; ok++; continue; }
        void* target = (void*)h->handler;
        if (!target && h->logLevel != LOG_NONE && slot < 256) { g_genSlots[slot] = h; target = (void*)g_genThunks[slot++]; }
        if (!target) { h->installed = true; ok++; continue; }
        uint8_t* thunk = AllocNearExe(16);
        if (!thunk) { LogLine("NOT hooked: %s (no memory near the exe)", h->name); continue; }
        thunk[0] = 0xFF; thunk[1] = 0x25; *(int32_t*)(thunk + 2) = 0; *(void**)(thunk + 6) = target;
        long long disp = (long long)(thunk - (s->leaRdx + 7));
        if (disp != (int32_t)disp) { LogLine("NOT hooked: %s (thunk out of range)", h->name); continue; }
        int32_t d = (int32_t)disp;
        WriteCode(s->leaRdx + 3, &d, 4);
        h->installed = true;
        ok++;
    }
    LogLine("hooks: %d/%u installed", ok, (unsigned)g_hooks.size());
    return ok > 0;
}

TGetter FindGetter(const char* name) {
    const RegSite* s = SiteFor(name, g_varAdd);
    if (!s) s = SiteFor(name, kInlineVar);
    return s ? (TGetter)s->func : nullptr;
}

TSetter FindSetter(const char* name) {
    const RegSite* s = SiteFor(name, g_varAdd);
    return s ? (TSetter)s->setter : nullptr;
}

// ---------------------------------------------------------------------------------------
// Calls and logging

static RefString* NewStaticStr(const char* s) {
    RefString* r = new RefString();
    r->str = _strdup(s);
    r->refCount = 0x10000000;
    r->size = (int)strlen(s);
    return r;
}

RValue RvStr(const char* s) {
    static std::unordered_map<std::string, RefString*> cache;
    auto it = cache.find(s);
    RefString* rs = it != cache.end() ? it->second : (cache[s] = NewStaticStr(s));
    RValue v; v.i64 = 0; v.rstr = rs; v.flags = 0; v.kind = VALUE_STRING;
    return v;
}

std::string FormatRV(const RValue& v) {
    char buf[96];
    switch (rv_kind(v)) {
    case VALUE_REAL: snprintf(buf, sizeof buf, "%g", v.real); return buf;
    case VALUE_INT32: snprintf(buf, sizeof buf, "%di", v.i32); return buf;
    case VALUE_INT64: snprintf(buf, sizeof buf, "%lldL", (long long)v.i64); return buf;
    case VALUE_BOOL: return v.real != 0 ? "true" : "false";
    case VALUE_UNDEFINED: return "undef";
    case VALUE_REF: snprintf(buf, sizeof buf, "ref%llx", (unsigned long long)v.i64); return buf;
    case VALUE_STRING: {
        std::string s = "\"";
        if (v.rstr && v.rstr->str) s.append(v.rstr->str, strnlen(v.rstr->str, 60));
        return s + "\"";
    }
    default: snprintf(buf, sizeof buf, "<kind %u>", rv_kind(v)); return buf;
    }
}

std::string FormatArgs(int argc, const RValue* args) {
    std::string s;
    for (int i = 0; i < argc && i < 12; i++) { if (i) s += ", "; s += FormatRV(args[i]); }
    return s;
}

static bool ShouldLog(Hook* h) {
    if (!g_logCalls || h->logLevel == LOG_NONE) return false;
    unsigned n = ++h->logged;
    switch (h->logLevel) {
    case LOG_RARE: return n <= 400;
    case LOG_FREQ: return n <= 40 || (n % 600) == 0;
    default: return n <= 15 || (n % 5000) == 0;
    }
}

void CallOrig(Hook* h, RValue* r, void* self, void* other, int argc, RValue* args) {
    h->calls++;
    h->frameCalls++;
    if (g_callObserver) g_callObserver(h, self);
    if (g_logCalls && h->logLevel != LOG_NONE) {
        std::string a = FormatArgs(argc, args);
        h->orig(r, self, other, argc, args);
        if (ShouldLog(h)) LogLine("call %s(%s) -> %s  [%s #%u]", h->name, a.c_str(), FormatRV(*r).c_str(), CallerTag(self), h->logged);
        return;
    }
    if (g_timeOrig) {
        long long t = QpcNow();
        h->orig(r, self, other, argc, args);
        g_origTicks += QpcNow() - t;
        return;
    }
    h->orig(r, self, other, argc, args);
}

RValue CallBuiltin(Hook* h, std::initializer_list<double> args) {
    RValue r = rv_real(0);
    RValue a[8];
    int n = 0;
    for (double d : args) if (n < 8) a[n++] = rv_real(d);
    if (h && h->orig) h->orig(&r, nullptr, nullptr, n, a);
    return r;
}

RValue CallBuiltinRV(Hook* h, void* self, int argc, RValue* args) {
    RValue r = rv_real(0);
    if (h && h->orig) h->orig(&r, self, self, argc, args);
    return r;
}

// ---------------------------------------------------------------------------------------
// GML context

static TGetter g_getEventType = nullptr, g_getEventNumber = nullptr, g_getObjIndex = nullptr;
static Hook* g_objGetName = nullptr;

int CurEventType() {
    RValue v = rv_real(-1);
    if (!g_getEventType || !g_getEventType(nullptr, INT_MIN, &v)) return -1;
    return (int)rv_num(v);
}

int CurEventNumber() {
    RValue v = rv_real(-1);
    if (!g_getEventNumber || !g_getEventNumber(nullptr, INT_MIN, &v)) return -1;
    return (int)rv_num(v);
}

int ObjIndexOf(void* inst) {
    if (!inst || !g_getObjIndex) return -1;
    RValue v = rv_real(-1);
    if (!g_getObjIndex(inst, INT_MIN, &v)) return -1;
    return (int)rv_num(v);
}

const char* ObjName(int idx) {
    static std::unordered_map<int, std::string> cache;
    if (idx < 0 || !g_objGetName || !g_objGetName->orig) return "?";
    auto it = cache.find(idx);
    if (it != cache.end()) return it->second.c_str();
    RValue r = CallBuiltin(g_objGetName, { (double)idx });
    std::string s = (rv_kind(r) == VALUE_STRING && r.rstr && r.rstr->str) ? r.rstr->str : "?";
    return (cache[idx] = s).c_str();
}

const char* CallerTag(void* self) {
    static char buf[160];
    int et = CurEventType(), en = CurEventNumber();
    static const char* kEv[] = { "Create", "Destroy", "Alarm", "Step", "Collision", "Keyboard", "Mouse", "Other", "Draw", "KeyPress", "KeyRelease", "Trigger", "CleanUp", "Gesture", "PreCreate" };
    const char* ev = (et >= 0 && et < 15) ? kEv[et] : "?";
    snprintf(buf, sizeof buf, "%s %s_%d", self ? ObjName(ObjIndexOf(self)) : "-", ev, en);
    return buf;
}

// ---------------------------------------------------------------------------------------

bool RtInit() {
    if (!ReadSections()) { LogLine("NOT started: exe sections not found (not a 64-bit GameMaker exe?)"); return false; }
    IndexRegistrations();
    auto anchor = [](const char* name) -> uint8_t* {
        auto it = g_sites.find(name);
        return it != g_sites.end() ? it->second.call : nullptr;
    };
    g_funcAdd = anchor("camera_set_view_size");
    g_varAdd = anchor("application_surface");
    size_t nf = 0, nv = 0;
    for (auto& kv : g_sites) { if (kv.second.call == g_funcAdd) nf++; else if (kv.second.call == g_varAdd) nv++; }
    LogLine("registrations: %u sites, %u functions, %u variables (Function_Add rva 0x%llx, Variable_Add rva 0x%llx)",
        (unsigned)g_sites.size(), (unsigned)nf, (unsigned)nv,
        (unsigned long long)(g_funcAdd ? g_funcAdd - g_mod.base : 0), (unsigned long long)(g_varAdd ? g_varAdd - g_mod.base : 0));
    if (!g_funcAdd || !g_varAdd || g_funcAdd == g_varAdd || nf < 500 || nv < 50) { LogLine("NOT started: builtin registration not recognised"); return false; }
    g_getEventType = FindGetter("event_type");
    g_getEventNumber = FindGetter("event_number");
    g_getObjIndex = FindGetter("object_index");
    g_objGetName = ResolveOnly("object_get_name");
    if (!g_getEventType || !g_getEventNumber || !g_getObjIndex) LogLine("note: event/object getters missing (%p %p %p)", (void*)g_getEventType, (void*)g_getEventNumber, (void*)g_getObjIndex);
    return true;
}

bool RtContextOk() { return g_getEventType && g_getEventNumber && g_getObjIndex && g_objGetName && g_objGetName->installed; }
