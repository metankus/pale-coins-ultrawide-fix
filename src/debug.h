// [Debug] test commands (see debug.cpp).
#pragma once

void DebugRegister(const wchar_t* gameDir);
void DebugTick(void* self);      // per frame from the xtend tick
extern bool g_liveOff;           // "live 0": behave like vanilla at runtime
