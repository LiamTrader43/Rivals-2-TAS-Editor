// The Rivals 2 TAS tool: hooks on the game's calls into SnapNet.
//
// Built into Rivals2TAS.dll, which Rivals2TAS.exe loads into the running
// game; inject_main.cpp points the game's import slots for the hooked
// functions (hooks.inc) at the Hook_<name> functions here.
// snapnet_client_connect is refused, so online matches can't start. Local matches connect through snapnet_client_connect_loopback,
// which is untouched.
//
// Signatures come from decompiling the real DLL (docs/NOTES.md).

#include <windows.h>
#include <shlobj.h>
#include <share.h>
#include <intrin.h>

#include <atomic>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>

#include "display.h"
#include "hotkeys.h"
#include "overlay.h"
#include "playback.h"
#include "project.h"
#include "shared.h"
#include "states.h"

namespace {

// --------------------------------------------------------------------------
// Real DLL
// --------------------------------------------------------------------------

HMODULE RealModule()
{
    static HMODULE module = LoadLibraryW(TasRealModuleName());
    return module;
}

template <typename T>
T Real(const char* name)
{
    return reinterpret_cast<T>(GetProcAddress(RealModule(), name));
}

// --------------------------------------------------------------------------
// Log: %LOCALAPPDATA%\Rivals2TAS\proxy.log
// --------------------------------------------------------------------------

CRITICAL_SECTION g_logLock;
FILE* g_log = nullptr;

void OpenLog()
{
    wchar_t* localAppData = nullptr;
    if (FAILED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &localAppData)))
        return;
    wchar_t path[MAX_PATH];
    swprintf_s(path, L"%s\\Rivals2TAS", localAppData);
    CreateDirectoryW(path, nullptr);
    wchar_t previous[MAX_PATH];
    swprintf_s(previous, L"%s\\Rivals2TAS\\proxy.previous.log", localAppData);
    swprintf_s(path, L"%s\\Rivals2TAS\\proxy.log", localAppData);
    CoTaskMemFree(localAppData);
    // The last session's log is kept, so a crash's log survives starting the
    // game again.
    MoveFileExW(path, previous, MOVEFILE_REPLACE_EXISTING);
    // Shared for reading, so the log can be watched while the game runs.
    g_log = _wfsopen(path, L"w", _SH_DENYWR);
}

void Log(const char* format, ...)
{
    if (!g_log)
        return;
    EnterCriticalSection(&g_logLock);
    SYSTEMTIME now;
    GetLocalTime(&now);
    fprintf(g_log, "[%02d:%02d:%02d.%03d] ", now.wHour, now.wMinute, now.wSecond, now.wMilliseconds);
    va_list args;
    va_start(args, format);
    vfprintf(g_log, format, args);
    va_end(args);
    fputc('\n', g_log);
    fflush(g_log);
    LeaveCriticalSection(&g_logLock);
}

// --------------------------------------------------------------------------
// Pointer annotation: which module a value points into, so callbacks in the
// configuration structs stand out.
// --------------------------------------------------------------------------

struct ModuleRange
{
    const char* label;
    uintptr_t base;
    uintptr_t end;
};

ModuleRange RangeOf(HMODULE module, const char* label)
{
    auto base = reinterpret_cast<uintptr_t>(module);
    if (!base)
        return { label, 0, 0 };
    auto dos = reinterpret_cast<IMAGE_DOS_HEADER*>(base);
    auto nt = reinterpret_cast<IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
    return { label, base, base + nt->OptionalHeader.SizeOfImage };
}

void DescribePointer(uintptr_t value, char* out, size_t size)
{
    const ModuleRange ranges[] = {
        RangeOf(GetModuleHandleW(nullptr), "game"),
        RangeOf(RealModule(), "snapnet"),
    };
    for (const auto& range : ranges)
    {
        if (range.base && value >= range.base && value < range.end)
        {
            sprintf_s(out, size, "%s+0x%llx", range.label,
                      static_cast<unsigned long long>(value - range.base));
            return;
        }
    }
    out[0] = '\0';
}

// The structs' real sizes aren't known yet, so reads are guarded: running
// past readable memory must not crash the game.
thread_local int t_expectFaults = 0;  // inside code that catches its own faults

bool SafeReadGuarded(const uint64_t* address, uint64_t* value)
{
    __try
    {
        *value = *address;
        return true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return false;
    }
}

bool SafeRead(const uint64_t* address, uint64_t* value)
{
    ++t_expectFaults;
    bool ok = SafeReadGuarded(address, value);
    --t_expectFaults;
    return ok;
}

// Logs a struct as 8-byte values, marking any that point into the game or
// SnapNet code (likely callbacks).
void DumpStruct(const char* label, const void* address, size_t bytes)
{
    if (!address)
    {
        Log("%s: null", label);
        return;
    }
    Log("%s at %p (%zu bytes):", label, address, bytes);
    auto values = static_cast<const uint64_t*>(address);
    for (size_t i = 0; i < bytes / 8; ++i)
    {
        uint64_t value;
        if (!SafeRead(values + i, &value))
        {
            Log("  +0x%03zx  (unreadable, stopping)", i * 8);
            return;
        }
        char where[64];
        DescribePointer(static_cast<uintptr_t>(value), where, sizeof(where));
        Log("  +0x%03zx  %016llx  %s", i * 8, static_cast<unsigned long long>(value), where);
    }
}

// --------------------------------------------------------------------------
// Frame counters, reported once a second instead of every frame.
// --------------------------------------------------------------------------

struct RateCounter
{
    const char* name;
    std::atomic<uint64_t> total{ 0 };
    std::atomic<uint64_t> windowCount{ 0 };
    std::atomic<ULONGLONG> windowStart{ 0 };

    void Tick()
    {
        total++;
        windowCount++;
        ULONGLONG now = GetTickCount64();
        ULONGLONG start = windowStart.load();
        if (start == 0)
        {
            windowStart = now;
        }
        else if (now - start >= 1000 && windowStart.compare_exchange_strong(start, now))
        {
            Log("%s: %llu calls in the last %llu ms (%llu total)", name,
                static_cast<unsigned long long>(windowCount.exchange(0)),
                static_cast<unsigned long long>(now - start),
                static_cast<unsigned long long>(total.load()));
        }
    }
};

RateCounter g_serverRun{ "snapnet_server_run" };
RateCounter g_clientInput{ "snapnet_client_run_input" };
RateCounter g_clientSimulation{ "snapnet_client_run_simulation" };

// How many bytes of each configuration struct to dump.
constexpr size_t kConfigDumpBytes = 0x200;

// --------------------------------------------------------------------------
// Frame control (Phase 2a)
//
// snapnet_server_run adds delta_time * time_scale * tick_rate to an
// accumulator and simulates one tick per whole unit. snapnet_client_run_input
// samples one input frame per whole unit of its own accumulator. Passing
// delta_time = 0 freezes both while network messages (the loopback link
// between them) keep flowing, so pausing never builds up time to catch up.
// --------------------------------------------------------------------------

constexpr size_t kServerAccumulator = 0x840;  // double
constexpr size_t kServerFrame = 0x8d4;        // int, server frame counter

// Client input clock (from snapnet_client_run_input). The input time is a
// double: whole part = input frame, fraction = progress to the next one.
// Each run adds delta_time * time_scale * speed * tick_rate and samples one
// input frame per whole number crossed. While the connection counts as
// interrupted (no server message for `timeout` ms, which a pause causes),
// delta_time is forced to 0 and nothing is sampled.
constexpr size_t kClientInterruptTimeout = 0x15c;  // int, ms; <= 0 disables the check
constexpr size_t kClientTickRate = 0x584;          // int
constexpr size_t kClientInputTime = 0x6d8;         // double
constexpr size_t kClientServerTimeA = 0x6e0;       // double, advanced with delta_time
constexpr size_t kClientServerTimeB = 0x758;       // double, advanced with delta_time
constexpr size_t kClientSpeed = 0x7ac;             // float, sync speed factor
constexpr size_t kClientTimeScale = 0x994;         // float

std::atomic<bool> g_paused{ false };
// A step goes request -> client samples the input frame -> server ticks, so
// the input has been sent before the server simulates that frame.
std::atomic<int> g_stepRequests{ 0 };        // from Num9 / "step n"
std::atomic<int> g_serverStepsPending{ 0 };  // input sampled, server may tick
std::atomic<bool> g_leadKnown{ false };  // reset on resume
std::atomic<int> g_lead{ 0 };            // client input frame minus server frame when paused
// The game's own frame advance (training mode): the SnapNet Unreal plugin's
// single-frame advance. Its world tick pauses the whole Unreal world with
// time dilation 0 while enabled, and for a requested step sets the time
// dilation so the next world frame covers exactly one tick. Disabling it
// restores time dilation 1. It allows this whenever the server runs in this
// process and the client is connected over loopback with no networked
// clients, which a local versus match satisfies. Training mode only adds UI.
//
// USnapNetSubsystem layout (from the plugin's server loop at 0x146491810 and
// its tick at 0x146489020):
constexpr size_t kSubsystemClientWrapper = 0x60;  // -> +0x90 = snapnet client*
constexpr size_t kClientWrapperClient = 0x90;
constexpr size_t kSubsystemServerWrapper = 0xf0;  // -> +0x130 = snapnet server*
constexpr size_t kServerWrapperServer = 0x130;
constexpr size_t kSubsystemAdvanceActive = 0xf8;     // bool, applied state
constexpr size_t kSubsystemAdvanceEnabled = 0xf9;    // bool, requested state
constexpr size_t kSubsystemAdvanceRequested = 0xfa;  // bool, one-step request

std::atomic<char*> g_subsystem{ nullptr };  // found by scanning the game thread's stack
std::atomic<void*> g_client{ nullptr };
std::atomic<int> g_pluginSteps{ 0 };         // queued steps, fed one per frame
std::atomic<int> g_nextSubsystemScan{ 0 };   // client frames until the next scan attempt

// The game's own save states (training mode), sent from versus as its
// RivalsSaveStateMessage; states.cpp keeps them as files.
std::atomic<int> g_saveStateType{ -1 };  // message type index, from registration

std::atomic<bool> g_trace{ false };
std::atomic<int> g_traceInputsLeft{ 0 };  // get_input calls still to log for the current step
std::atomic<void*> g_server{ nullptr };

bool SafeCopyGuarded(void* destination, const void* source, size_t bytes)
{
    __try
    {
        memcpy(destination, source, bytes);
        return true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return false;
    }
}

bool SafeCopy(void* destination, const void* source, size_t bytes)
{
    ++t_expectFaults;
    bool ok = SafeCopyGuarded(destination, source, bytes);
    --t_expectFaults;
    return ok;
}

// --------------------------------------------------------------------------
// Crash logger: if the game is about to crash, the log says where, with the
// call stack (module + offset; the game exe also as an address at its
// preferred base, 0x14..., to look up with tools/dis.py). It only logs; the
// game's own crash handling carries on as usual.
// --------------------------------------------------------------------------

void DescribeAddress(uintptr_t address, char* out, size_t size)
{
    HMODULE module = nullptr;
    char path[MAX_PATH] = "?";
    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCWSTR>(address), &module) &&
        module)
        GetModuleFileNameA(module, path, MAX_PATH);
    const char* name = strrchr(path, '\\') ? strrchr(path, '\\') + 1 : path;
    uintptr_t offset = address - reinterpret_cast<uintptr_t>(module);
    if (module && module == GetModuleHandleW(nullptr))
        snprintf(out, size, "%s+0x%llx (0x%llx)", name, static_cast<unsigned long long>(offset),
                 static_cast<unsigned long long>(0x140000000ull + offset));
    else if (module)
        snprintf(out, size, "%s+0x%llx", name, static_cast<unsigned long long>(offset));
    else
        snprintf(out, size, "0x%llx", static_cast<unsigned long long>(address));
}

LONG CALLBACK CrashLogger(EXCEPTION_POINTERS* info)
{
    DWORD code = info->ExceptionRecord->ExceptionCode;
    switch (code)
    {
    case EXCEPTION_ACCESS_VIOLATION:
    case EXCEPTION_ILLEGAL_INSTRUCTION:
    case EXCEPTION_PRIV_INSTRUCTION:
    case EXCEPTION_STACK_OVERFLOW:
    case EXCEPTION_INT_DIVIDE_BY_ZERO:
    case 0xC0000374:  // heap corruption
    case 0xC0000409:  // stack buffer overrun
        break;
    default:
        return EXCEPTION_CONTINUE_SEARCH;
    }
    if (t_expectFaults > 0)
        return EXCEPTION_CONTINUE_SEARCH;
    static std::atomic<int> logged{ 0 };
    if (logged++ >= 5)
        return EXCEPTION_CONTINUE_SEARCH;
    ++t_expectFaults;  // the walk below reads the stack carefully, and mustn't report itself

    char where[192];
    DescribeAddress(reinterpret_cast<uintptr_t>(info->ExceptionRecord->ExceptionAddress), where, sizeof(where));
    if (code == EXCEPTION_ACCESS_VIOLATION && info->ExceptionRecord->NumberParameters >= 2)
    {
        ULONG_PTR kind = info->ExceptionRecord->ExceptionInformation[0];
        Log("CRASH: access violation at %s, %s address 0x%llx", where,
            kind == 0 ? "reading" : kind == 1 ? "writing" : "executing",
            static_cast<unsigned long long>(info->ExceptionRecord->ExceptionInformation[1]));
    }
    else
        Log("CRASH: exception 0x%08lx at %s", code, where);

    // The faulting thread's call stack, unwound from the exception's context.
    CONTEXT context = *info->ContextRecord;
    for (int depth = 0; depth < 40 && context.Rip; ++depth)
    {
        DescribeAddress(static_cast<uintptr_t>(context.Rip), where, sizeof(where));
        Log("    %2d  %s", depth, where);
        DWORD64 imageBase = 0;
        PRUNTIME_FUNCTION function = RtlLookupFunctionEntry(context.Rip, &imageBase, nullptr);
        if (function)
        {
            void* handlerData = nullptr;
            DWORD64 establisher = 0;
            RtlVirtualUnwind(UNW_FLAG_NHANDLER, imageBase, context.Rip, function, &context, &handlerData,
                             &establisher, nullptr);
        }
        else
        {
            uint64_t returnAddress = 0;
            if (!SafeCopyGuarded(&returnAddress, reinterpret_cast<const void*>(context.Rsp), sizeof(returnAddress)))
                break;
            context.Rip = returnAddress;
            context.Rsp += 8;
        }
    }
    --t_expectFaults;
    return EXCEPTION_CONTINUE_SEARCH;
}

int ReadInt(const void* base, size_t offset, int fallback = -1)
{
    int value;
    return base && SafeCopy(&value, static_cast<const char*>(base) + offset, sizeof(value)) ? value : fallback;
}

// Takes one pending step if there is one.
bool TakeStep(std::atomic<int>& pending)
{
    int count = pending.load();
    while (count > 0)
    {
        if (pending.compare_exchange_weak(count, count - 1))
            return true;
    }
    return false;
}

// Runs the real snapnet_client_run_input so that it samples exactly one input
// frame. Time scale and speed are set to 1 and the input clock's fraction to
// 0.75, then half a frame of time is passed in: 0.75 + 0.5 crosses exactly
// one whole number, with room for float rounding either way. The interrupt
// check is disabled for the call, and everything else the extra time touched
// is put back.
void SampleOneInputFrame(char* client, void (*run)(void*, float))
{
    float timeScale, speed;
    double serverTimeA, serverTimeB, inputTime;
    int timeout, rate;
    memcpy(&timeScale, client + kClientTimeScale, sizeof(float));
    memcpy(&speed, client + kClientSpeed, sizeof(float));
    memcpy(&serverTimeA, client + kClientServerTimeA, sizeof(double));
    memcpy(&serverTimeB, client + kClientServerTimeB, sizeof(double));
    memcpy(&inputTime, client + kClientInputTime, sizeof(double));
    memcpy(&timeout, client + kClientInterruptTimeout, sizeof(int));
    memcpy(&rate, client + kClientTickRate, sizeof(int));
    if (rate <= 0)
        rate = 60;

    const float one = 1.0f;
    const int noTimeout = 0;
    double whole = static_cast<double>(static_cast<int>(inputTime));
    double primed = whole + 0.75;
    memcpy(client + kClientTimeScale, &one, sizeof(float));
    memcpy(client + kClientSpeed, &one, sizeof(float));
    memcpy(client + kClientInterruptTimeout, &noTimeout, sizeof(int));
    memcpy(client + kClientInputTime, &primed, sizeof(double));

    run(client, 0.5f / static_cast<float>(rate));

    double next = whole + 1.0;
    memcpy(client + kClientInputTime, &next, sizeof(double));
    memcpy(client + kClientTimeScale, &timeScale, sizeof(float));
    memcpy(client + kClientSpeed, &speed, sizeof(float));
    memcpy(client + kClientInterruptTimeout, &timeout, sizeof(int));
    memcpy(client + kClientServerTimeA, &serverTimeA, sizeof(double));
    memcpy(client + kClientServerTimeB, &serverTimeB, sizeof(double));
}

// --------------------------------------------------------------------------
// The SnapNet plugin's single-frame advance (see kSubsystem* above)
// --------------------------------------------------------------------------

uintptr_t ReadPtr(uintptr_t address)
{
    uintptr_t value = 0;
    if (address < 0x10000 || address > 0x00007ffffffffff0 || (address & 7))
        return 0;
    return SafeCopy(&value, reinterpret_cast<const void*>(address), sizeof(value)) ? value : 0;
}

// True if `candidate` is the USnapNetSubsystem that owns this server and client.
bool IsSubsystem(uintptr_t candidate, void* server, void* client)
{
    uintptr_t serverWrapper = ReadPtr(candidate + kSubsystemServerWrapper);
    if (!serverWrapper || ReadPtr(serverWrapper + kServerWrapperServer) != reinterpret_cast<uintptr_t>(server))
        return false;
    uintptr_t clientWrapper = ReadPtr(candidate + kSubsystemClientWrapper);
    return clientWrapper && ReadPtr(clientWrapper + kClientWrapperClient) == reinterpret_cast<uintptr_t>(client);
}

// Called from the game thread inside the plugin's tick: the subsystem
// pointer is somewhere in the callers' frames. Scans up to 64 KB of stack.
char* FindSubsystemOnStack(void* server, void* client)
{
    auto tib = reinterpret_cast<NT_TIB*>(NtCurrentTeb());
    auto top = reinterpret_cast<uintptr_t>(tib->StackBase);
    auto here = reinterpret_cast<uintptr_t>(_AddressOfReturnAddress()) & ~uintptr_t(7);
    uintptr_t end = here + 0x10000 < top ? here + 0x10000 : top;
    for (uintptr_t slot = here; slot < end; slot += 8)
    {
        uintptr_t candidate = *reinterpret_cast<uintptr_t*>(slot);
        if (candidate >= 0x10000 && candidate <= 0x00007fff00000000 && !(candidate & 7) &&
            IsSubsystem(candidate, server, client))
            return reinterpret_cast<char*>(candidate);
    }
    return nullptr;
}

// The subsystem for the current match, or null (then the proxy falls back to
// its own SnapNet-level stepping).
char* Subsystem()
{
    char* subsystem = g_subsystem;
    if (subsystem && IsSubsystem(reinterpret_cast<uintptr_t>(subsystem), g_server, g_client))
        return subsystem;
    return nullptr;
}

bool PluginAdvanceEnabled(char* subsystem)
{
    return subsystem && *reinterpret_cast<volatile uint8_t*>(subsystem + kSubsystemAdvanceEnabled) != 0;
}

void SetPluginAdvance(char* subsystem, bool enabled)
{
    g_pluginSteps = 0;
    *reinterpret_cast<volatile uint8_t*>(subsystem + kSubsystemAdvanceRequested) = 0;
    *reinterpret_cast<volatile uint8_t*>(subsystem + kSubsystemAdvanceEnabled) = enabled ? 1 : 0;
    Log("frame advance (game's own): %s", enabled ? "paused" : "resumed");
}

// --------------------------------------------------------------------------
// Training mode's hitbox display, in any local match. URivalsGameInstance
// holds the training menu's debug-draw flags; its SetDebugDraw* functions
// (0x146658f70..) only store a bool, and the hitbox renderer
// (0x14676a6a9) draws from them with no training-mode check. Only the menu
// toggle (ToggleDebugDrawing, 0x14665bc11) is gated to training mode.
//
// The game instance is the SnapNet subsystem's outer (or its world's
// OwningGameInstance), checked with Unreal's IsA before anything is written.
// --------------------------------------------------------------------------

constexpr uintptr_t kRivalsGameInstanceClass = 0xd1bb8f8;  // RVA of the cached UClass* (StaticClass 0x1465ada30)
constexpr size_t kObjectClass = 0x10;       // UObjectBase::ClassPrivate
constexpr size_t kObjectOuter = 0x20;       // UObjectBase::OuterPrivate
constexpr size_t kStructBaseChain = 0x30;   // UStruct: base chain array, then its depth
constexpr size_t kStructBaseDepth = 0x38;
constexpr size_t kWorldGameInstance = 0x228;  // UWorld::OwningGameInstance
// URivalsGameInstance's debug-draw flags (bools):
//   +0x2a1 stage collision, +0x2a2 DI lines, +0x2a3 hitboxes, +0x2a4 item grab boxes
constexpr size_t kDrawHitboxes = 0x2a3;

std::atomic<char*> g_gameInstance{ nullptr };
std::atomic<int> g_hitboxRequest{ -1 };  // -1 none, else the state to set
std::atomic<int> g_hitboxState{ -1 };    // -1 unknown (no game instance found yet)

int ReadInt32(uintptr_t address)
{
    int value = 0;
    return SafeCopy(&value, reinterpret_cast<const void*>(address), sizeof(value)) ? value : -1;
}

// Unreal's fast IsA: the class's base chain holds `cls` at its depth.
bool IsA(uintptr_t object, uintptr_t cls)
{
    uintptr_t objectClass = ReadPtr(object + kObjectClass);
    if (!objectClass || !cls)
        return false;
    int depth = ReadInt32(cls + kStructBaseDepth);
    int objectDepth = ReadInt32(objectClass + kStructBaseDepth);
    if (depth < 0 || depth > objectDepth || objectDepth > 64)
        return false;
    uintptr_t chain = ReadPtr(objectClass + kStructBaseChain);
    return chain && ReadPtr(chain + static_cast<uintptr_t>(depth) * 8) == cls + kStructBaseChain;
}

char* GameInstance(char* subsystem)
{
    if (!TasGameBuildKnown())
        return nullptr;
    uintptr_t cls = ReadPtr(TasGameBase() + kRivalsGameInstanceClass);
    char* cached = g_gameInstance;
    if (cached && IsA(reinterpret_cast<uintptr_t>(cached), cls))
        return cached;
    if (!subsystem || !cls)
        return nullptr;
    // A game instance subsystem's outer is the game instance; a world
    // subsystem's is the world, which points at it.
    uintptr_t outer = ReadPtr(reinterpret_cast<uintptr_t>(subsystem) + kObjectOuter);
    for (int level = 0; level < 3 && outer; ++level)
    {
        uintptr_t candidates[] = { outer, ReadPtr(outer + kWorldGameInstance) };
        for (uintptr_t candidate : candidates)
        {
            if (candidate && IsA(candidate, cls))
            {
                g_gameInstance = reinterpret_cast<char*>(candidate);
                Log("found the game instance at %p (hitbox display available)", reinterpret_cast<void*>(candidate));
                return reinterpret_cast<char*>(candidate);
            }
        }
        outer = ReadPtr(outer + kObjectOuter);
    }
    return nullptr;
}

// Once per frame on the game thread: applies a pending hitbox request and
// notes the current state for the overlay.
void UpdateDebugDraw(char* subsystem)
{
    char* gameInstance = GameInstance(subsystem);
    if (!gameInstance)
    {
        g_hitboxState = -1;
        return;
    }
    auto flag = reinterpret_cast<volatile uint8_t*>(gameInstance + kDrawHitboxes);
    int request = g_hitboxRequest.exchange(-1);
    if (request >= 0)
    {
        *flag = static_cast<uint8_t>(request);
        Log("hitboxes: %s", request ? "shown" : "hidden");
    }
    g_hitboxState = *flag ? 1 : 0;
}

// --------------------------------------------------------------------------
// Is a match actually being played? Save states are only safe then: not on
// the main menu, in character or stage select, on the Versus screen (where
// the stage and characters load) or on results. URivalsGameInstance's
// session state (copied from the simulation every frame, 0x14667d610) says
// which screen it is; GetSessionState returns it. The game's own CanPause
// (0x146643340) also waits until the match has run 10 frames, so this does
// too. And without a SnapNet session (the main menu) client_run_input stops
// being called, so a stale state times out.
// --------------------------------------------------------------------------

constexpr size_t kSessionState = 0x38d;  // ERivalsSessionState
enum SessionState
{
    kSessionNone,             // main menu and the like
    kSessionCharacterSelect,
    kSessionStageSelect,
    kSessionVersusScreen,     // the stage and characters are loading
    kSessionGameplay,
    kSessionResults,
};
constexpr int kGameplaySettleFrames = 10;
constexpr ULONGLONG kSessionTimeoutMs = 1000;

std::atomic<int> g_sessionState{ -1 };  // -1: unknown (no game instance)
std::atomic<int> g_gameplayStart{ INT32_MIN };  // server frame Gameplay began at
std::atomic<ULONGLONG> g_lastSessionTick{ 0 };

// Once per frame on the game thread.
void UpdateSession(char* subsystem)
{
    char* gameInstance = GameInstance(subsystem);
    int state = gameInstance ? *reinterpret_cast<volatile uint8_t*>(gameInstance + kSessionState) : -1;
    int previous = g_sessionState.exchange(state);
    int frame = TasServerFrame();
    if (state != kSessionGameplay)
        g_gameplayStart = INT32_MIN;
    else if (previous != kSessionGameplay)
        // Seen for the first time mid-match (the tool loaded late): already settled.
        g_gameplayStart = previous < 0 ? frame - kGameplaySettleFrames : frame;
    if (state != previous)
        Log("session state: %d", state);
    g_lastSessionTick = GetTickCount64();

    // Match frames start at the first frame of gameplay, and each game of a
    // set is a new match. (On a game build the tool doesn't know, the session
    // state can't be read, so frames count from the session's start.)
    bool unknownBuild = !TasGameBuildKnown();
    bool start = (state == kSessionGameplay && previous != kSessionGameplay) || (unknownBuild && !states::InGameplay());
    if (start && frame >= 0)
    {
        states::StartGameplay(frame);
        playback::OnNewMatch();
        project::OnNewMatch();
        Log("gameplay started: match frame 0 is server frame %d%s", frame,
            unknownBuild ? " (unknown game build: counting from the session's start)" : "");
    }
    else if (previous == kSessionGameplay && state != kSessionGameplay)
    {
        Log("gameplay ended at match frame %d", states::MatchFrame(frame));
        states::EndGameplay();
    }
}

// --------------------------------------------------------------------------
// Input sampling. snapnet_client_create copies the game's
// input_sample_function (client config callback [3], the game's
// 0x146463160) to client+0x118; the client calls it once per local player
// per input frame to write that player's input into a bitwriter. The proxy
// swaps in a wrapper there, so it can replace the input (TAS overlay).
// --------------------------------------------------------------------------

constexpr size_t kClientInputSampler = 0x118;
using InputSampler = int (*)(void* writer, int localPlayer, void* user);
std::atomic<InputSampler> g_gameInputSampler{ nullptr };

// After the game writes a local player's input: shows the real input in
// that player's overlay panel, then rewrites it with the recording during playback,
// or with the overlay's inputs while they're in use. The writer is SnapNet's
// input record for one frame; its frame number is at +0x40 (client and
// server frames share one numbering). seek() flushes the bitwriter's pending
// bits into its buffer first.
constexpr size_t kInputRecordFrame = 0x40;

int InputSamplerHook(void* writer, int localPlayer, void* user)
{
    InputSampler game = g_gameInputSampler;
    int result = game ? game(writer, localPlayer, user) : 0;
    bool playing = playback::Active();
    bool shown = overlay::InputShown(localPlayer);
    if (!result || (!playing && !shown))
        return result;

    auto seek = Real<void (*)(void*, uint64_t)>("snapnet_bitwriter_seek");
    seek(writer, 0);
    uint64_t bits = Real<uint64_t (*)(void*)>("snapnet_bitwriter_get_length")(writer);
    auto data = Real<const uint8_t* (*)(void*)>("snapnet_bitwriter_get_data")(writer);
    uint8_t bytes[32] = {};
    if (!data || bits < 96 || bits > 8 * sizeof(bytes) || !SafeCopy(bytes, data, static_cast<size_t>((bits + 7) / 8)))
    {
        seek(writer, bits);  // leave it as the game wrote it
        return result;
    }
    if (shown)
        overlay::SetLive(localPlayer, bytes, bits);

    bool rewrite = false;
    if (playing)
    {
        int frame = -1;
        if (SafeCopy(&frame, static_cast<char*>(writer) + kInputRecordFrame, sizeof(frame)))
            rewrite = playback::Apply(states::MatchFrame(frame), localPlayer, bytes, bits);
    }
    else if (overlay::OverrideActive(localPlayer))
    {
        overlay::ApplyTo(localPlayer, bytes, bits);
        rewrite = true;
    }
    if (!rewrite)
    {
        seek(writer, bits);
        return result;
    }

    Real<void (*)(void*, uint64_t)>("snapnet_bitwriter_set_length")(writer, 0);
    alignas(8) uint8_t reader[64] = {};
    Real<void (*)(void*, const void*, uint64_t)>("snapnet_bitreader_init")(reader, bytes, bits);
    if (!Real<int (*)(void*, void*, uint64_t)>("snapnet_bitwriter_copy")(writer, reader, bits))
        Log("input: couldn't rewrite the sampled input");
    return result;
}

void InstallInputSampler(void* client)
{
    if (!client)
        return;
    auto slot = reinterpret_cast<InputSampler*>(static_cast<char*>(client) + kClientInputSampler);
    if (*slot != &InputSamplerHook)
    {
        g_gameInputSampler = *slot;
        *slot = &InputSamplerHook;
    }
    char where[64];
    DescribePointer(reinterpret_cast<uintptr_t>(g_gameInputSampler.load()), where, sizeof(where));
    Log("input sampler hooked (game's is %s)", where);
}

// --------------------------------------------------------------------------
// Late attach: the injected tool can load after this session's netcode was
// set up (SnapNet's session starts when local versus is entered, before
// character select), so snapnet_client_create and the message registrations
// already happened without the hooks. The client hook catches up on both.
//
// Reliable message types, from snapnet_client_send_reliable_message and
// snapnet_registry_register_reliable_message: client+0x4f8 is the registry;
// registry+0x60 is the message table (+0x08 entries, +0x18 entry size,
// +0x24 count). An entry's index is its type, and it starts with the name.
// --------------------------------------------------------------------------

constexpr size_t kClientRegistry = 0x4f8;
constexpr size_t kRegistryMessages = 0x60;

int FindReliableMessageType(void* client, const char* wanted)
{
    uintptr_t registry = 0, entries = 0;
    uint64_t stride = 0;
    int count = 0;
    if (!SafeCopy(&registry, static_cast<char*>(client) + kClientRegistry, sizeof(registry)) || !registry)
        return -1;
    const char* table = reinterpret_cast<const char*>(registry + kRegistryMessages);
    if (!SafeCopy(&entries, table + 0x08, sizeof(entries)) || !SafeCopy(&stride, table + 0x18, sizeof(stride)) ||
        !SafeCopy(&count, table + 0x24, sizeof(count)))
        return -1;
    if (!entries || stride < 8 || stride > 0x100 || count <= 0 || count > 4096)
        return -1;
    const size_t length = strlen(wanted) + 1;
    for (int i = 0; i < count; ++i)
    {
        uintptr_t name = 0;
        char text[64] = {};
        if (SafeCopy(&name, reinterpret_cast<const void*>(entries + i * stride), sizeof(name)) && name &&
            SafeCopy(text, reinterpret_cast<const void*>(name), length) && memcmp(text, wanted, length) == 0)
            return i;
    }
    return -1;
}

int g_lateLookupCountdown = 0;

void CatchUpLateAttach(void* client)
{
    auto sampler = reinterpret_cast<InputSampler*>(static_cast<char*>(client) + kClientInputSampler);
    if (*sampler && *sampler != &InputSamplerHook)
    {
        Log("late attach: this session started before the tool loaded; catching up");
        InstallInputSampler(client);
    }
    if (g_saveStateType < 0 && --g_lateLookupCountdown <= 0)
    {
        g_lateLookupCountdown = 60;  // about once a second until found
        int type = FindReliableMessageType(client, "RivalsSaveStateMessage");
        if (type >= 0)
        {
            g_saveStateType = type;
            Log("late attach: RivalsSaveStateMessage is type %d (from the client's registry)", type);
        }
    }
}

// Input capture: records each player's input into the TAS project, per
// match frame, as the server's simulation reads it; and logs it whenever it
// changes (used to decode the input format).
constexpr size_t kServerSimulation = 0x708;  // server + 0x708 = its simulation
uint8_t g_lastInput[4][32];
uint64_t g_lastInputBits[4];

void CaptureInput(void* simulation, int player, void* reader)
{
    void* server = g_server;
    if (!server || player < 0 || player >= 4 || simulation != static_cast<char*>(server) + kServerSimulation)
        return;
    uint8_t bytes[32] = {};
    uint64_t bits = reader ? Real<uint64_t (*)(void*)>("snapnet_bitreader_get_length")(reader) : 0;
    auto data = reader ? Real<const uint8_t* (*)(void*)>("snapnet_bitreader_get_data")(reader) : nullptr;
    size_t count = static_cast<size_t>((bits + 7) / 8);
    if (count > sizeof(bytes))
        count = sizeof(bytes);
    if (!data || !SafeCopy(bytes, data, count))
        return;
    // The match's history (and, in read+write on the movie, the movie).
    project::RecordInput(states::MatchFrame(ReadInt(server, kServerFrame)), player, bytes, bits);
    if (bits == g_lastInputBits[player] && memcmp(bytes, g_lastInput[player], sizeof(bytes)) == 0)
        return;
    memcpy(g_lastInput[player], bytes, sizeof(bytes));
    g_lastInputBits[player] = bits;
    char hex[3 * sizeof(bytes) + 1] = {};
    for (size_t i = 0; i < count; ++i)
        sprintf_s(hex + 3 * i, 4, "%02x ", bytes[i]);
    Log("input p%d frame %d (%llu bits): %s", player, ReadInt(server, kServerFrame),
        static_cast<unsigned long long>(bits), hex);
}

// --------------------------------------------------------------------------
// Control pipe: \\.\pipe\Rivals2TAS, one text command per connection, one
// line back. tools/tas.py is the client.
// --------------------------------------------------------------------------

constexpr wchar_t kPipeName[] = L"\\\\.\\pipe\\Rivals2TAS";

// Pause / step / resume, used by the hotkeys and the pipe. They use the
// game's own frame advance when the subsystem is known, else the proxy's
// SnapNet-level stepping.
bool IsPaused()
{
    return PluginAdvanceEnabled(Subsystem()) || g_paused;
}

void Pause()
{
    if (char* subsystem = Subsystem())
    {
        if (!PluginAdvanceEnabled(subsystem))
            SetPluginAdvance(subsystem, true);
        return;
    }
    if (!g_paused)
    {
        g_paused = true;
        Log("paused at server frame %d (proxy stepping)", ReadInt(g_server.load(), kServerFrame));
    }
}

void Resume()
{
    if (char* subsystem = Subsystem())
    {
        if (PluginAdvanceEnabled(subsystem))
            SetPluginAdvance(subsystem, false);
    }
    g_stepRequests = 0;
    g_serverStepsPending = 0;
    g_paused = false;
    g_leadKnown = false;
}

void Step(int count)
{
    if (PluginAdvanceEnabled(Subsystem()))
        g_pluginSteps += count;  // fed to the plugin one per frame
    else
        g_stepRequests += count;
}

void HandleCommand(const char* command, char* reply, size_t replySize)
{
    int count = 1;
    char word[32] = {};
    sscanf_s(command, "%31s %d", word, static_cast<unsigned>(sizeof(word)), &count);

    if (strcmp(word, "pause") == 0)
    {
        Pause();
        sprintf_s(reply, replySize, "paused at frame %d", states::MatchFrame(ReadInt(g_server.load(), kServerFrame)));
    }
    else if (strcmp(word, "resume") == 0)
    {
        Resume();
        sprintf_s(reply, replySize, "resumed");
    }
    else if (strcmp(word, "step") == 0)
    {
        if (!IsPaused())
        {
            sprintf_s(reply, replySize, "error: pause first");
            return;
        }
        if (count < 1 || count > 3600)
        {
            sprintf_s(reply, replySize, "error: step count must be 1 to 3600");
            return;
        }
        Step(count);
        sprintf_s(reply, replySize, "stepping %d frame(s)", count);
    }
    else if (strcmp(word, "save") == 0)
    {
        bool classic = project::GetWorkflow() == project::Workflow::Classic;
        states::RequestSave();
        sprintf_s(reply, replySize, classic ? "saving a new state" : "making a new branch");
    }
    else if (strcmp(word, "load") == 0)
    {
        // "load" = the selected state/branch, "load n" = number n (1-based, as listed)
        bool classic = project::GetWorkflow() == project::Workflow::Classic;
        int index = strstr(command, " ") ? count - 1 : -1;
        states::RequestLoad(index);
        sprintf_s(reply, replySize, "loading %s %d", classic ? "state" : "branch",
                  index < 0 ? states::Selected() + 1 : index + 1);
    }
    else if (strcmp(word, "branches") == 0 || strcmp(word, "states") == 0)
    {
        bool classic = project::GetWorkflow() == project::Workflow::Classic;
        int n = states::Count(), used = sprintf_s(reply, replySize, "%d %s", n, classic ? "state(s)" : "branch(es)");
        for (int i = 0; i < n && used > 0 && static_cast<size_t>(used) + 64 < replySize; ++i)
        {
            char label[96];
            states::Label(i, label, sizeof(label));
            used += sprintf_s(reply + used, replySize - used, "%s %s", i == states::Selected() ? "\n>" : "\n ", label);
        }
    }
    else if (strcmp(word, "status") == 0)
    {
        sprintf_s(reply, replySize, "%s, frame %d, steps pending %d, frame advance: %s, trace %s",
                  IsPaused() ? "paused" : "running", states::MatchFrame(ReadInt(g_server.load(), kServerFrame)),
                  g_stepRequests.load() + g_serverStepsPending.load() + g_pluginSteps.load(),
                  Subsystem() ? "game's own" : "proxy stepping (game's not found yet)", g_trace ? "on" : "off");
    }
    else if (strcmp(word, "goto") == 0 || strcmp(word, "seek") == 0)
    {
        // "goto n": go to movie frame n (load the save state before it, replay to it)
        int frame = -1;
        if (sscanf_s(command, "%*s %d", &frame) != 1 || frame < 0)
        {
            sprintf_s(reply, replySize, "error: goto <frame>");
            return;
        }
        playback::SeekTo(frame);
        char text[160];
        playback::Describe(text, sizeof(text));
        sprintf_s(reply, replySize, "%s", text);
    }
    else if (strcmp(word, "branch") == 0)
    {
        // Classic: "branch n" plays the branch to state n (1-based, as listed)
        if (!strstr(command, " ") || count < 1)
        {
            sprintf_s(reply, replySize, "error: branch <state number>");
            return;
        }
        playback::PlayBranch(count - 1);
        char text[160];
        playback::Describe(text, sizeof(text));
        sprintf_s(reply, replySize, "%s", text);
    }
    else if (strcmp(word, "workflow") == 0)
    {
        // "workflow" shows it; "workflow classic" / "workflow pianoroll" sets it.
        // "workflow pianoroll <n>" starts the piano roll from the branch to
        // classic state n (1-based, as listed).
        int state = 0;
        if (strstr(command, " classic"))
            project::SetWorkflow(project::Workflow::Classic);
        else if (strstr(command, " piano"))
        {
            const char* error = nullptr;
            if (sscanf_s(command, "%*s %*s %d", &state) == 1 && state >= 1)
            {
                if (!project::SwitchToPianoRoll(state - 1, &error))
                {
                    sprintf_s(reply, replySize, "error: %s", error);
                    return;
                }
            }
            else
                project::SetWorkflow(project::Workflow::PianoRoll);
        }
        char text[200];
        project::Message(text, sizeof(text));
        sprintf_s(reply, replySize, "workflow: %s\n%s",
                  project::GetWorkflow() == project::Workflow::Classic ? "classic" : "piano roll", text);
    }
    else if (strcmp(word, "mode") == 0 || strcmp(word, "play") == 0)
    {
        // "mode" shows it; "mode ro" / "mode rw" sets it; classic "play" =
        // read-only and load the selected state (plays the movie from it).
        if (strcmp(word, "play") == 0 || strstr(command, " ro"))
            playback::SetReadOnly(true);
        else if (strstr(command, " rw"))
            playback::SetReadOnly(false);
        if (strcmp(word, "play") == 0)
            states::RequestLoad(-1);
        char text[160];
        playback::Describe(text, sizeof(text));
        sprintf_s(reply, replySize, "%s", text);
    }
    else if (strcmp(word, "project") == 0)
    {
        // "project", "project save", "project new|open|saveas <path>"
        char action[16] = {};
        int used = 0;
        sscanf_s(command, "%*s %15s %n", action, static_cast<unsigned>(sizeof(action)), &used);
        const char* rest = used > 0 ? command + used : "";
        wchar_t path[MAX_PATH] = L"";
        MultiByteToWideChar(CP_UTF8, 0, rest, -1, path, MAX_PATH);
        // Trim spaces and quotes around the path.
        size_t length = wcslen(path);
        while (length && (path[length - 1] == L' ' || path[length - 1] == L'"' || path[length - 1] == L'\r' ||
                          path[length - 1] == L'\n'))
            path[--length] = L'\0';
        if (path[0] == L'"')
            memmove(path, path + 1, length * sizeof(wchar_t));
        bool needsPath = strcmp(action, "new") == 0 || strcmp(action, "open") == 0 || strcmp(action, "saveas") == 0;
        bool ok = true;
        if (needsPath && !*path)
        {
            sprintf_s(reply, replySize, "error: give a file path, e.g. project %s C:\\TAS\\run.r2m", action);
            return;
        }
        if (strcmp(action, "new") == 0)
            ok = project::New(path);
        else if (strcmp(action, "open") == 0)
            ok = project::Open(path);
        else if (strcmp(action, "saveas") == 0)
            ok = project::SaveAs(path);
        else if (strcmp(action, "save") == 0)
            ok = project::SaveNow();
        else if (*action)
        {
            sprintf_s(reply, replySize, "error: project [save | new <path> | open <path> | saveas <path>]");
            return;
        }
        char text[200];
        if (ok)
            project::Describe(text, sizeof(text));
        else
            project::Message(text, sizeof(text));
        char file[MAX_PATH * 3];
        WideCharToMultiByte(CP_UTF8, 0, project::Path().c_str(), -1, file, sizeof(file), nullptr, nullptr);
        sprintf_s(reply, replySize, "%s%s\n%s", ok ? "" : "error: ", text, file);
    }
    else if (strcmp(word, "trace") == 0)
    {
        g_trace = strstr(command, "off") == nullptr;
        sprintf_s(reply, replySize, "trace %s", g_trace ? "on" : "off");
    }
    else if (strcmp(word, "hitboxes") == 0)
    {
        // "hitboxes" toggles; "hitboxes on" / "hitboxes off" sets.
        bool shown = strstr(command, " on") ? true : strstr(command, " off") ? false : display::Hitboxes() != 1;
        display::SetHitboxes(shown);
        sprintf_s(reply, replySize, "hitboxes %s%s", shown ? "on" : "off",
                  display::Hitboxes() < 0 ? " (applies once a match is running)" : "");
    }
    else
    {
        sprintf_s(reply, replySize,
                  "error: unknown command (pause, resume, step [n], save, load [n], states|branches, "
                  "mode [ro|rw], workflow [classic|pianoroll], classic: play, branch <n>; piano roll: goto <frame>; "
                  "project, status, hitboxes [on|off], trace on|off)");
    }
}

// Hotkeys (hotkeys.h: customizable in the Settings panel; by default the
// number pad with Num Lock on). Only while the game window is focused, so
// typing elsewhere does nothing.

bool GameIsFocused()
{
    DWORD pid = 0;
    GetWindowThreadProcessId(GetForegroundWindow(), &pid);
    return pid == GetCurrentProcessId();
}

void OnHotkey(hotkeys::Action action)
{
    switch (action)
    {
    case hotkeys::kFrameAdvance:
        if (!IsPaused())
            Pause();
        else
            Step(1);
        break;
    case hotkeys::kResume:
        Resume();
        break;
    case hotkeys::kSaveState:
        states::RequestSave();
        break;
    case hotkeys::kLoadState:
        states::RequestLoad(-1);
        break;
    case hotkeys::kPreviousState:
        states::SelectRelative(-1);
        break;
    case hotkeys::kNextState:
        states::SelectRelative(1);
        break;
    case hotkeys::kToggleMode:
        playback::ToggleMode();
        break;
    case hotkeys::kToggleOverlay:
        overlay::Toggle();
        break;
    case hotkeys::kToggleHitboxes:
        display::SetHitboxes(display::Hitboxes() != 1);
        break;
    case hotkeys::kTogglePianoRoll:
        overlay::TogglePianoRoll();
        break;
    default:
        break;
    }
}

DWORD WINAPI HotkeyThread(LPVOID)
{
    bool wasDown[hotkeys::kActionCount] = {};
    auto down = [](hotkeys::Binding b) { return b.key && (GetAsyncKeyState(b.key) & 0x8000) != 0; };
    for (;;)
    {
        Sleep(2);
        if (hotkeys::PollCapture())
        {
            // Rebinding in the Settings panel: no hotkeys, and a key still
            // held when it ends doesn't fire.
            for (int i = 0; i < hotkeys::kActionCount; ++i)
                wasDown[i] = true;
            continue;
        }
        int mods = hotkeys::CurrentModifiers();
        for (int i = 0; i < hotkeys::kActionCount; ++i)
        {
            auto action = static_cast<hotkeys::Action>(i);
            hotkeys::Binding binding = hotkeys::Get(action);
            bool isDown = down(binding);
            if (isDown && !wasDown[i] && binding.mods == mods && GameIsFocused())
                OnHotkey(action);
            wasDown[i] = isDown;
        }
    }
}

DWORD WINAPI PipeThread(LPVOID)
{
    for (;;)
    {
        HANDLE pipe = CreateNamedPipeW(kPipeName, PIPE_ACCESS_DUPLEX,
                                       PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_WAIT, 1, 512, 512, 0,
                                       nullptr);
        if (pipe == INVALID_HANDLE_VALUE)
        {
            Log("control pipe: CreateNamedPipe failed (%lu)", GetLastError());
            return 1;
        }
        if (ConnectNamedPipe(pipe, nullptr) || GetLastError() == ERROR_PIPE_CONNECTED)
        {
            char command[256] = {};
            DWORD read = 0;
            if (ReadFile(pipe, command, sizeof(command) - 1, &read, nullptr))
            {
                command[read] = '\0';
                char reply[256];
                HandleCommand(command, reply, sizeof(reply));
                Log("control: \"%s\" -> %s", command, reply);
                DWORD written = 0;
                WriteFile(pipe, reply, static_cast<DWORD>(strlen(reply)), &written, nullptr);
                FlushFileBuffers(pipe);
            }
        }
        DisconnectNamedPipe(pipe);
        CloseHandle(pipe);
    }
}

}  // namespace

// shared.h
void TasLog(const char* format, ...)
{
    char line[1024];
    va_list args;
    va_start(args, format);
    vsnprintf(line, sizeof(line), format, args);
    va_end(args);
    Log("%s", line);
}

bool TasSafeCopy(void* destination, const void* source, size_t bytes)
{
    return SafeCopy(destination, source, bytes);
}

void TasExpectFaults(bool expecting)
{
    t_expectFaults += expecting ? 1 : -1;
}

void* TasRealExport(const char* name)
{
    return reinterpret_cast<void*>(GetProcAddress(RealModule(), name));
}

uintptr_t TasGameBase()
{
    return reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
}

void TasPause()
{
    Pause();
}

void TasStep(int frames)
{
    if (frames > 0)
        Step(frames);
}

bool TasMatchRunning(const char** why)
{
    if (GetTickCount64() - g_lastSessionTick > kSessionTimeoutMs)
    {
        *why = "No match running";
        return false;
    }
    int state = g_sessionState;
    int start = g_gameplayStart;
    int frame = TasServerFrame();
    if (state == kSessionVersusScreen || (state == kSessionGameplay && (frame < 0 || start == INT32_MIN ||
                                                                         frame - start < kGameplaySettleFrames)))
    {
        *why = "The match is still loading";
        return false;
    }
    if (state != kSessionGameplay)
    {
        *why = "Save states only work during a match";
        return false;
    }
    return true;
}

bool TasGameBuildKnown()
{
    static const uint32_t stamp = [] {
        auto base = reinterpret_cast<const uint8_t*>(TasGameBase());
        auto dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
        auto nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
        uint32_t value = nt->FileHeader.TimeDateStamp;
        if (value == kTasGameBuild)
            Log("game build %08x: known", value);
        else
            Log("game build %08x is not the one this tool was made for (%08x): save states and hitboxes are "
                "off until the tool is updated; frame advance and inputs still work",
                value, kTasGameBuild);
        return value;
    }();
    return stamp == kTasGameBuild;
}

void display::SetHitboxes(bool shown)
{
    g_hitboxRequest = shown ? 1 : 0;
}

int display::Hitboxes()
{
    int request = g_hitboxRequest;
    return request >= 0 ? request : g_hitboxState.load();  // a pending change shows right away
}

int TasServerFrame()
{
    return ReadInt(g_server.load(), kServerFrame);
}

// --------------------------------------------------------------------------
// Hooks (listed in hooks.inc)
// --------------------------------------------------------------------------

extern "C" {

// Online block. Online matches connect through here; refusing means the
// client never starts connecting, as if the server were unreachable.
void Hook_snapnet_client_connect(void* client)
{
    Log("BLOCKED snapnet_client_connect(client=%p): online play is disabled while the TAS tool is loaded",
        client);
}

void Hook_snapnet_client_connect_loopback(void* client, void* transport)
{
    Log("snapnet_client_connect_loopback(client=%p, transport=%p): local match", client, transport);
    Real<void (*)(void*, void*)>("snapnet_client_connect_loopback")(client, transport);
}

void* Hook_snapnet_transport_dtls_create()
{
    void* transport = Real<void* (*)()>("snapnet_transport_dtls_create")();
    Log("snapnet_transport_dtls_create() -> %p (online transport created; connecting is still blocked)", transport);
    return transport;
}

uint64_t Hook_snapnet_registry_register_entity(void* registry, const char* name, uint64_t typeHash)
{
    uint64_t index = Real<uint64_t (*)(void*, const char*, uint64_t)>("snapnet_registry_register_entity")(
        registry, name, typeHash);
    Log("register_entity(registry=%p, \"%s\", hash=0x%08llx) -> %lld", registry, name ? name : "(null)",
        static_cast<unsigned long long>(typeHash & 0xffffffff), static_cast<long long>(static_cast<int32_t>(index)));
    return index;
}

void* Hook_snapnet_server_create(void* configuration, void* second)
{
    Log("snapnet_server_create(configuration=%p, second=%p)", configuration, second);
    DumpStruct("server configuration", configuration, kConfigDumpBytes);
    DumpStruct("server second argument", second, kConfigDumpBytes);
    void* server = Real<void* (*)(void*, void*)>("snapnet_server_create")(configuration, second);
    Log("snapnet_server_create -> %p", server);
    return server;
}

void* Hook_snapnet_client_create(void* configuration, void* second)
{
    Log("snapnet_client_create(configuration=%p, second=%p)", configuration, second);
    DumpStruct("client configuration", configuration, kConfigDumpBytes);
    DumpStruct("client second argument", second, kConfigDumpBytes);
    void* client = Real<void* (*)(void*, void*)>("snapnet_client_create")(configuration, second);
    Log("snapnet_client_create -> %p", client);
    InstallInputSampler(client);
    states::ResetMatchFrame();  // each game's start is a new match (UpdateSession)
    // New match: find its subsystem again.
    g_subsystem = nullptr;
    g_client = nullptr;
    g_nextSubsystemScan = 0;
    g_pluginSteps = 0;
    return client;
}

void Hook_snapnet_server_run(void* server, float deltaTime)
{
    g_serverRun.Tick();
    g_server = server;
    auto run = Real<void (*)(void*, float)>("snapnet_server_run");

    // The plugin's server loop holds the subsystem too (see the client hook).
    if (!Subsystem() && g_client && g_nextSubsystemScan == 1)
    {
        if (char* subsystem = FindSubsystemOnStack(server, g_client))
        {
            g_subsystem = subsystem;
            Log("found the SnapNet subsystem at %p (server loop): Num9 uses the game's own frame advance",
                subsystem);
        }
    }

    if (!g_paused)
    {
        run(server, deltaTime);
        return;
    }
    if (!TakeStep(g_serverStepsPending))
    {
        run(server, 0.0f);  // frozen; network messages still flow
        return;
    }

    // Exactly one tick: an accumulator of exactly 1.0 runs one tick and drops
    // to 0, ending the loop.
    int before = ReadInt(server, kServerFrame);
    double one = 1.0;
    memcpy(static_cast<char*>(server) + kServerAccumulator, &one, sizeof(one));
    if (g_trace)
        g_traceInputsLeft = 16;
    run(server, 0.0f);
    if (g_trace)
        Log("step: server frame %d -> %d", before, ReadInt(server, kServerFrame));
}

void Hook_snapnet_client_run_input(void* client, float deltaTime)
{
    g_clientInput.Tick();
    auto run = Real<void (*)(void*, float)>("snapnet_client_run_input");
    g_client = client;
    CatchUpLateAttach(client);

    // Find the SnapNet plugin's subsystem for the game's own frame advance.
    // Scans are cheap but not free, so at most once a second until found.
    char* subsystem = Subsystem();
    if (!subsystem && g_server && --g_nextSubsystemScan <= 0)
    {
        g_nextSubsystemScan = 60;
        subsystem = FindSubsystemOnStack(g_server, client);
        g_subsystem = subsystem;
        if (subsystem)
            Log("found the SnapNet subsystem at %p: Num9 uses the game's own frame advance", subsystem);
    }
    overlay::SetStatus(IsPaused(), subsystem != nullptr, states::MatchFrame(ReadInt(g_server.load(), kServerFrame)));
    UpdateDebugDraw(subsystem);
    UpdateSession(subsystem);

    // Queued steps go to the plugin one at a time; it clears the request
    // once it has advanced that frame.
    if (PluginAdvanceEnabled(subsystem) && g_pluginSteps > 0 &&
        *reinterpret_cast<volatile uint8_t*>(subsystem + kSubsystemAdvanceRequested) == 0 &&
        *reinterpret_cast<volatile uint8_t*>(subsystem + kSubsystemAdvanceActive) != 0)
    {
        g_pluginSteps--;
        *reinterpret_cast<volatile uint8_t*>(subsystem + kSubsystemAdvanceRequested) = 1;
        if (g_trace)
            Log("step (game's own): server frame %d", ReadInt(g_server.load(), kServerFrame));
    }

    // Save states (files), on the game thread.
    states::OnGameThread(client, subsystem, g_saveStateType, ReadInt(g_server.load(), kServerFrame));

    if (!g_paused)
    {
        run(client, deltaTime);
        return;
    }
    // Keep the client exactly as far ahead of the server as it was when the
    // pause began, so each server step gets a freshly sampled input frame
    // (the controller state at the moment of the step).
    char* c = static_cast<char*>(client);
    double inputTime = 0.0;
    memcpy(&inputTime, c + kClientInputTime, sizeof(inputTime));
    int clientFrame = static_cast<int>(inputTime);
    int serverFrame = ReadInt(g_server.load(), kServerFrame);
    // Out of range means the client's input clock hasn't started.
    if (serverFrame < 0 || !(inputTime >= 0.0 && inputTime < 268435456.0))
    {
        run(client, 0.0f);
        return;
    }
    if (!g_leadKnown)
    {
        int lead = clientFrame - serverFrame;
        g_lead = lead < 0 ? 0 : (lead > 30 ? 30 : lead);
        g_leadKnown = true;
        Log("pause: client input frame %d, server frame %d, lead %d", clientFrame, serverFrame, g_lead.load());
    }

    // Input frames the client is missing: normally 0, plus 1 for a new step
    // request (the frame the server is about to simulate). The server is
    // only released once that frame's input has been sampled and sent.
    int needed = serverFrame + g_serverStepsPending + g_lead - clientFrame;
    bool stepping = false;
    if (needed <= 0 && g_serverStepsPending == 0 && TakeStep(g_stepRequests))
    {
        stepping = true;
        needed = 1;
    }
    if (needed <= 0)
    {
        run(client, 0.0f);  // frozen
        return;
    }
    if (needed > 10)
        needed = 10;

    for (int i = 0; i < needed; ++i)
        SampleOneInputFrame(c, run);
    if (stepping)
        g_serverStepsPending++;

    if (g_trace)
    {
        memcpy(&inputTime, c + kClientInputTime, sizeof(inputTime));
        Log("step: client input frame %d -> %d (server frame %d, lead %d)", clientFrame,
            static_cast<int>(inputTime), serverFrame, g_lead.load());
    }
}

// The overlay's inputs belong to the frame being simulated. The client
// samples input a few frames ahead of the server (its lead), so rewriting
// only the sample (InputSamplerHook) lands each change that many frame
// advances late: the button ticked now shows up a few steps later. So the
// stored input is also rewritten in place as each simulation (server and
// client prediction) reads it. In place, so get_previous_input sees the same
// thing and a held button stays a single press.
void OverrideStoredInput(void* simulation, void* reader, int player)
{
    // Playback goes through the server's reads (keyed by its frame); the
    // client's prediction gets the recording from the sampler instead.
    void* server = g_server;
    bool serverRead = server && simulation == static_cast<char*>(server) + kServerSimulation;
    bool playing = playback::Active();
    if (!reader || (playing && !serverRead) || (!playing && !overlay::OverrideActive(player)))
        return;
    uint64_t bits = Real<uint64_t (*)(void*)>("snapnet_bitreader_get_length")(reader);
    auto data = const_cast<uint8_t*>(Real<const uint8_t* (*)(void*)>("snapnet_bitreader_get_data")(reader));
    uint8_t bytes[32] = {};
    size_t count = static_cast<size_t>((bits + 7) / 8);
    if (!data || bits < 96 || bits > 8 * sizeof(bytes) || !SafeCopy(bytes, data, count))
        return;
    uint8_t before[32];
    memcpy(before, bytes, sizeof(before));
    if (playing)
        playback::Apply(states::MatchFrame(ReadInt(server, kServerFrame)), player, bytes, bits);
    else
        overlay::ApplyTo(player, bytes, bits);
    if (memcmp(before, bytes, count) == 0)
        return;
    if (!SafeCopy(data, bytes, count))
        return;
    // Start the reader over on the rewritten bits, as get_input returns it.
    Real<void (*)(void*, const void*, uint64_t)>("snapnet_bitreader_init")(reader, data, bits);
}

// Applies playback or the overlay to the input being read, then records the
// server's input and logs it when it changes (and each player's input during
// a traced step).
void* Hook_snapnet_simulation_get_input(void* simulation, int player)
{
    void* reader = Real<void* (*)(void*, int)>("snapnet_simulation_get_input")(simulation, player);
    OverrideStoredInput(simulation, reader, player);
    CaptureInput(simulation, player, reader);
    if (g_trace && g_traceInputsLeft > 0)
    {
        g_traceInputsLeft--;
        uint8_t bytes[16] = {};
        uint64_t bits = reader ? Real<uint64_t (*)(void*)>("snapnet_bitreader_get_length")(reader) : 0;
        auto data = reader ? Real<const uint8_t* (*)(void*)>("snapnet_bitreader_get_data")(reader) : nullptr;
        size_t count = static_cast<size_t>((bits + 7) / 8);
        if (count > sizeof(bytes))
            count = sizeof(bytes);
        char hex[3 * sizeof(bytes) + 1] = {};
        if (data && SafeCopy(bytes, data, count))
        {
            for (size_t i = 0; i < count; ++i)
                sprintf_s(hex + 3 * i, 4, "%02x ", bytes[i]);
        }
        Log("  get_input(simulation=%p, player=%d) -> %llu bits: %s", simulation, player,
            static_cast<unsigned long long>(bits), hex);
    }
    return reader;
}

void Hook_snapnet_client_run_simulation(void* client)
{
    g_clientSimulation.Tick();
    Real<void (*)(void*)>("snapnet_client_run_simulation")(client);
}

// Message capture. Reliable message types are indexed in registration order
// per registry; logging both lets a captured send be matched to its type
// name (e.g. URivalsSaveStateMessage).
uint32_t Hook_snapnet_registry_register_reliable_message(void* registry, const char* name, uint32_t hash)
{
    uint32_t index = Real<uint32_t (*)(void*, const char*, uint32_t)>("snapnet_registry_register_reliable_message")(
        registry, name, hash);
    if (name && strcmp(name, "RivalsSaveStateMessage") == 0)
    {
        g_saveStateType = static_cast<int>(index);
        Log("register_reliable_message: RivalsSaveStateMessage is type %d", static_cast<int>(index));
    }
    return index;
}

// Save states: the game's SaveState starts by creating a bitwriter; the
// return address identifies it and its frame holds the registry and slot.
void* Hook_snapnet_bitwriter_create()
{
    void* writer = Real<void* (*)()>("snapnet_bitwriter_create")();
    states::OnBitwriterCreated(reinterpret_cast<void**>(_AddressOfReturnAddress()));
    return writer;
}

// Likewise for the game's LoadState, to reset the match frame counter.
void* Hook_snapnet_bitreader_create()
{
    void* reader = Real<void* (*)()>("snapnet_bitreader_create")();
    states::OnBitreaderCreated(reinterpret_cast<void**>(_AddressOfReturnAddress()));
    return reader;
}

uint64_t Hook_snapnet_client_send_reliable_message(void* client, int localPlayer, int type, const void* data,
                                                   uint64_t size)
{
    char hex[3 * 64 + 1] = {};
    uint8_t bytes[64] = {};
    size_t count = size < sizeof(bytes) ? static_cast<size_t>(size) : sizeof(bytes);
    if (data && SafeCopy(bytes, data, count))
    {
        for (size_t i = 0; i < count; ++i)
            sprintf_s(hex + 3 * i, 4, "%02x ", bytes[i]);
    }
    uint64_t result = Real<uint64_t (*)(void*, int, int, const void*, uint64_t)>(
        "snapnet_client_send_reliable_message")(client, localPlayer, type, data, size);
    Log("send_reliable_message(client=%p, local player %d, type %d, %llu bytes) -> %llu: %s", client, localPlayer,
        type, static_cast<unsigned long long>(size), static_cast<unsigned long long>(result), hex);
    return result;
}

}  // extern "C"

const TasHook kTasHooks[] = {
#define TAS_HOOK(name) { #name, reinterpret_cast<void*>(&Hook_##name) },
#include "hooks.inc"
#undef TAS_HOOK
};
const size_t kTasHookCount = sizeof(kTasHooks) / sizeof(kTasHooks[0]);

BOOL WINAPI DllMain(HINSTANCE self, DWORD reason, LPVOID)
{
    if (reason == DLL_PROCESS_ATTACH)
    {
        InitializeCriticalSection(&g_logLock);
        if (!TasAttach(self))
            return FALSE;
        OpenLog();
        Log("Rivals 2 TAS tool loaded (%s): frame control, save states, online block", TasBuildName());
        AddVectoredExceptionHandler(1, CrashLogger);
        TasGameBuildKnown();  // logs the game build
        hotkeys::Load();
        // Creating a thread here is safe; it only starts running after the
        // loader lock is released.
        if (HANDLE thread = CreateThread(nullptr, 0, PipeThread, nullptr, 0, nullptr))
            CloseHandle(thread);
        if (HANDLE thread = CreateThread(nullptr, 0, HotkeyThread, nullptr, 0, nullptr))
            CloseHandle(thread);
        overlay::Start();
        project::Start();
    }
    return TRUE;
}
