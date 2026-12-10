// GameMaker VM (bytecode) x64 runtime access for Pale Coins.
//
// The runner registers every builtin at start-up with
//   mov r8d,argc ; lea rdx,F_impl ; lea rcx,"name" ; call Function_Add
// and every builtin variable with
//   (xor r8d,r8d | lea r8,setter) ; lea rdx,getter ; lea rcx,"name" ; call Variable_BuiltIn_Add.
// The mod rewrites the `lea rdx` displacement of the hooked functions in DllMain (before the
// exe's entry point), so the runner registers a near thunk to the mod's handler instead: every
// call from GML (the VM calls builtins only through that table) reaches the mod. Everything is
// found by byte patterns and checked; a mismatch logs "NOT ..." and leaves that part vanilla.
#pragma once
#include "gm.h"
#include <cstddef>
#include <initializer_list>
#include <string>
#include <vector>

enum LogLevel { LOG_NONE = 0, LOG_RARE = 1, LOG_FREQ = 2, LOG_NOISY = 3 };

struct Hook {
    const char* name = nullptr;
    TRoutine handler = nullptr;   // nullptr: log-only redirect (or resolve-only when logLevel = LOG_NONE)
    int logLevel = LOG_NONE;
    bool redirect = true;         // false: only resolve orig
    TRoutine orig = nullptr;
    unsigned long long calls = 0;
    unsigned logged = 0;
    unsigned frameCalls = 0;      // [Debug] Stats
    bool installed = false;       // registration found (and redirected when redirect)
};

// Builtin variable getter: bool get(CInstance* self, int arrayIndex, RValue* out)
typedef bool (*TGetter)(void* self, int arrayIndex, RValue* out);
typedef bool (*TSetter)(void* self, int arrayIndex, RValue* val);

struct Module {
    uint8_t* base = nullptr;
    uint8_t* text = nullptr; size_t textSize = 0;
    uint8_t* rdata = nullptr; size_t rdataSize = 0;
    uint8_t* data = nullptr; size_t dataSize = 0;
    bool InText(uintptr_t p) const { return p >= (uintptr_t)text && p < (uintptr_t)text + textSize; }
    bool InRData(uintptr_t p) const { return p >= (uintptr_t)rdata && p < (uintptr_t)rdata + rdataSize; }
};
extern Module g_mod;

// DllMain: sections + registration index. Then AddHook()/ResolveOnly() and RtInstall().
void RtSimulateMissing(const std::string& names);   // [Debug] Simulate: treat these builtins (comma separated) as missing - update test
bool RtInit();
bool RtContextOk();                        // event_type/event_number/object_index getters + object_get_name found
Hook* AddHook(const char* name, TRoutine handler, int logLevel = LOG_NONE);
Hook* ResolveOnly(const char* name);
bool RtInstall();                          // patch the registration sites of all added hooks
TGetter FindGetter(const char* name);      // builtin variable getter (from its registration), nullptr if missing
TSetter FindSetter(const char* name);
extern std::vector<Hook*> g_hooks;
extern bool g_logCalls;
extern void (*g_callObserver)(Hook* h, void* self);   // [Debug] Stats: called by CallOrig
extern bool g_timeOrig;                    // [Debug] CallOrig adds the game's own time to g_origTicks
extern long long g_origTicks;              //         (the mod's cost measurement leaves it out)

// Calls and logging.
void CallOrig(Hook* h, RValue* r, void* self, void* other, int argc, RValue* args);
RValue CallBuiltin(Hook* h, std::initializer_list<double> args);
RValue CallBuiltinRV(Hook* h, void* self, int argc, RValue* args);
RValue RvStr(const char* s);               // static string RValue (never freed by the runner)
std::string FormatRV(const RValue& v);
std::string FormatArgs(int argc, const RValue* args);

// Context of the running GML code (from builtin variable getters, valid inside handlers).
int CurEventType();                        // event_type (8 = draw), -1 unknown
int CurEventNumber();                      // event_number (0 draw, 64 draw gui, 72-77 ...)
int ObjIndexOf(void* inst);                // object_index of an instance, -1 unknown
const char* ObjName(int objIndex);         // object name (cached), "?" unknown
const char* CallerTag(void* self);         // "obj_x Draw_64" for logs

uint8_t* AllocNearExe(size_t n);           // RWX memory within +-2 GB of the exe
long long QpcNow();
double QpcMs(long long ticks);
