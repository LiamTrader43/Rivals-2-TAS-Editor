// Helpers proxy.cpp shares with the other source files.
#pragma once

#include <windows.h>

#include <cstddef>
#include <cstdint>

// Writes a line to %LOCALAPPDATA%\Rivals2TAS\proxy.log.
void TasLog(const char* format, ...);

// memcpy that returns false instead of crashing on unreadable memory.
bool TasSafeCopy(void* destination, const void* source, size_t bytes);

// An export of the game's SnapNetCore.dll.
void* TasRealExport(const char* name);

template <typename T>
T TasReal(const char* name)
{
    return reinterpret_cast<T>(TasRealExport(name));
}

// The game exe's base address; game functions are at base + RVA.
uintptr_t TasGameBase();

// The SnapNet server's frame counter (ticks since the match's server was
// created; never goes back), or -1 without a match.
int TasServerFrame();

// --------------------------------------------------------------------------
// How the TAS code is attached to the game (inject_main.cpp): Rivals2TAS.dll,
// loaded into the running game by Rivals2TAS.exe; no game files change.
// --------------------------------------------------------------------------

// The hooked SnapNet functions (proxy/hooks.inc), defined in proxy.cpp.
struct TasHook
{
    const char* name;
    void* function;
};
extern const TasHook kTasHooks[];
extern const size_t kTasHookCount;

// The DLL that has the real SnapNet functions.
const wchar_t* TasRealModuleName();

// The build's name, for the log.
const char* TasBuildName();

// Called from DllMain before anything starts. Returns false to refuse to
// load.
bool TasAttach(HINSTANCE self);
