// Save states on disk. See states.h and docs/NOTES.md ("Save states").
//
// The game's FRivalsRegistry::SaveState(registry, world, slot, view) fills
// one of 10 slots (registry+0x50, 0x48 bytes each):
//   +0x00  snapnet bitwriter* holding every entity's serialized state
//   +0x08  0x30 bytes of camera/view
//   +0x38  TArray of entity records {int32 id, pad, UClass* class, int32 owner, pad} (0x18 bytes)
// LoadState rebuilds the match from a slot: destroys entities not listed,
// spawns missing ones by class and owner, then deserializes them all.
// A file stores the same things, with class *names* instead of pointers.

#include "states.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <unordered_map>
#include <vector>

#include "playback.h"
#include "project.h"
#include "shared.h"

namespace states
{
namespace
{

// --------------------------------------------------------------------------
// Game build specifics (Rivals2-Win64-Shipping.exe, TimeDateStamp below)
// --------------------------------------------------------------------------

constexpr uint32_t kGameBuildStamp = kTasGameBuild;
constexpr uintptr_t kPreferredBase = 0x140000000;
// Return address of SaveState's (0x1466c14b0) call to snapnet_bitwriter_create.
constexpr uintptr_t kRvaSaveStateCreateReturn = 0x1466c155a - kPreferredBase;
// Return address of LoadState's (0x1466c09d0) call to snapnet_bitreader_create
// (it then rebuilds the match from the slot).
constexpr uintptr_t kRvaLoadStateCreateReturn = 0x1466c0e07 - kPreferredBase;
// SaveState's frame, relative to that call's return-address slot: its
// registry argument (rcx home slot) and the slot record it saves into.
constexpr size_t kFrameRegistry = 0x1e8;
constexpr size_t kFrameSlot = 0x78;
constexpr uintptr_t kRvaFNameToString = 0x1420ffbe0 - kPreferredBase;  // (const FName*, FString*)
constexpr uintptr_t kRvaFMemoryFree = 0x141fa1550 - kPreferredBase;   // (void*)
constexpr uintptr_t kRvaGMalloc = 0x14cedaaf0 - kPreferredBase;       // FMalloc*; Malloc at vtable+0x28

constexpr size_t kRegistrySlots = 0x50;
constexpr int kSlotCount = 10;
constexpr size_t kSlotSize = 0x48;
constexpr size_t kSlotCamera = 0x08;
constexpr size_t kCameraSize = 0x30;
constexpr size_t kSlotEntities = 0x38;  // TArray: data, int32 num, int32 max
constexpr size_t kEntitySize = 0x18;
constexpr size_t kUObjectClass = 0x10;
constexpr size_t kUObjectName = 0x18;

// USnapNetSubsystem -> entity class registry (TMap<UClass*, int32> at +0x10),
// through the server or client wrapper. Validated before use.
constexpr size_t kSubsystemClientWrapper = 0x60;
constexpr size_t kSubsystemServerWrapper = 0xf0;

// RivalsSaveStateMessage payload for slot 0 (captured in training mode).
constexpr uint8_t kMessageSave = 0x08;
constexpr uint8_t kMessageLoad = 0x88;

// --------------------------------------------------------------------------
// Memory helpers
// --------------------------------------------------------------------------

uintptr_t ReadPtr(uintptr_t address)
{
    uintptr_t value = 0;
    if (address < 0x10000 || address > 0x00007ffffffffff0)
        return 0;
    return TasSafeCopy(&value, reinterpret_cast<const void*>(address), sizeof(value)) ? value : 0;
}

int32_t ReadI32(uintptr_t address, int32_t fallback = -1)
{
    int32_t value;
    return address >= 0x10000 && TasSafeCopy(&value, reinterpret_cast<const void*>(address), sizeof(value))
               ? value
               : fallback;
}

bool LooksLikePointer(uintptr_t value)
{
    return value >= 0x10000 && value <= 0x00007fff00000000 && !(value & 7);
}

uintptr_t Game(uintptr_t rva)
{
    return TasGameBase() + rva;
}

void GameFree(void* pointer)
{
    if (pointer)
        reinterpret_cast<void (*)(void*)>(Game(kRvaFMemoryFree))(pointer);
}

void* GameMalloc(size_t bytes)
{
    uintptr_t malloc = ReadPtr(Game(kRvaGMalloc));
    uintptr_t vtable = ReadPtr(malloc);
    uintptr_t function = ReadPtr(vtable + 0x28);
    if (!malloc || !function)
        return nullptr;
    return reinterpret_cast<void* (*)(uintptr_t, size_t, uint32_t)>(function)(malloc, bytes, 8);
}

struct FString
{
    wchar_t* data;
    int32_t num;
    int32_t max;
};

// Separate from ObjectName: __try can't be used where C++ objects unwind.
bool CallFNameToStringGuarded(const uint64_t* name, FString* text)
{
    __try
    {
        reinterpret_cast<void (*)(const uint64_t*, FString*)>(Game(kRvaFNameToString))(name, text);
        return true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return false;
    }
}

bool CallFNameToString(const uint64_t* name, FString* text)
{
    TasExpectFaults(true);
    bool ok = CallFNameToStringGuarded(name, text);
    TasExpectFaults(false);
    return ok;
}

// A UObject's name (its FName at +0x18), e.g. a class "BP_Foo_C". Empty if
// it can't be read.
std::string ObjectName(uintptr_t object)
{
    uint64_t name = 0;
    if (!LooksLikePointer(object) ||
        !TasSafeCopy(&name, reinterpret_cast<const void*>(object + kUObjectName), sizeof(name)))
        return {};
    FString text{};
    if (!CallFNameToString(&name, &text))
        return {};
    std::string out;
    for (int32_t i = 0; text.data && i < text.num && text.data[i]; ++i)
        out += text.data[i] < 128 ? static_cast<char>(text.data[i]) : '?';
    GameFree(text.data);
    return out;
}

// --------------------------------------------------------------------------
// State
// --------------------------------------------------------------------------

CRITICAL_SECTION g_lock;  // g_message
char g_message[160] = "";

// 0 none, 1 new branch, 2 load a branch (g_requestIndex), 3 load the anchor
// at g_requestFrame (going to a frame).
enum Request
{
    kNoRequest,
    kSaveBranch,
    kLoadBranch,
    kLoadAnchor,
};
std::atomic<int> g_request{ kNoRequest };
std::atomic<int> g_requestIndex{ -1 };
std::atomic<int> g_requestFrame{ -1 };
bool g_savingAnchor = false;  // the save in progress is an automatic one (quiet)
int g_anchorRetryFrame = INT32_MIN;  // after a failed automatic save, wait until this frame

// From the bitwriter hook (inside the game's SaveState).
std::atomic<uintptr_t> g_capturedRegistry{ 0 };
std::atomic<uintptr_t> g_capturedSlot{ 0 };
std::atomic<int> g_capturedMatchFrame{ -1 };

// Match frame = server frame - g_frameOffset. Loading sets the offset when
// the game's LoadState runs, to the frame the file was saved at.
constexpr int kNoFrame = INT32_MIN;
std::atomic<int> g_frameOffset{ 0 };
std::atomic<bool> g_inGameplay{ false };  // match frames only count during gameplay
std::atomic<int> g_loadMatchFrame{ kNoFrame };  // waiting for our load to run

enum class Phase
{
    Idle,
    WaitSaveForFile,  // saving: wait for SaveState, then write the slot to a file
    WaitSaveForLoad,  // loading: a fresh save finds the registry and live classes first
};
Phase g_phase = Phase::Idle;
int g_waitFrames = 0;

struct Entity
{
    int32_t id;
    int32_t owner;
    std::string className;
};

struct StateFile
{
    uint32_t buildStamp = 0;
    int32_t matchFrame = -1;
    uint8_t camera[kCameraSize] = {};
    std::vector<Entity> entities;
    uint64_t bits = 0;
    std::vector<uint8_t> data;
};
StateFile g_pendingLoad;
std::wstring g_pendingLoadName;

std::unordered_map<std::string, uintptr_t> g_classes;  // name -> UClass*, this session
uintptr_t g_classesRegistry = 0;  // the game registry g_classes was built for
// A new match: its classes may be different objects (the last match's can be
// freed), so g_classes is rebuilt. The registry itself lives as long as the
// game instance, so its address alone doesn't show a new match.
std::atomic<bool> g_classesStale{ false };

void EnsureInit();

void SetMessage(const char* format, ...)
{
    char text[sizeof(g_message)];
    va_list args;
    va_start(args, format);
    vsnprintf(text, sizeof(text), format, args);
    va_end(args);
    EnsureInit();  // also called from the hotkey and overlay threads
    EnterCriticalSection(&g_lock);
    strcpy_s(g_message, text);
    LeaveCriticalSection(&g_lock);
    TasLog("save states: %s", text);
}

void EnsureInit()
{
    static INIT_ONCE once = INIT_ONCE_STATIC_INIT;
    InitOnceExecuteOnce(
        &once, [](PINIT_ONCE, PVOID, PVOID*) -> BOOL {
            InitializeCriticalSection(&g_lock);
            return TRUE;
        },
        nullptr, nullptr);
}

// --------------------------------------------------------------------------
// Entity classes: name -> UClass* for this session
// --------------------------------------------------------------------------

// Reads TMap<UClass*, int32> elements ({key, value, hash next, hash index},
// 0x18 bytes) at `map`; skips free slots. Returns how many were added.
int ReadClassMap(uintptr_t map)
{
    uintptr_t data = ReadPtr(map);
    int32_t num = ReadI32(map + 8, 0), max = ReadI32(map + 12, 0);
    if (!LooksLikePointer(data) || num <= 0 || num > 4096 || max < num)
        return 0;
    std::vector<uint8_t> elements(static_cast<size_t>(num) * 0x18);
    if (!TasSafeCopy(elements.data(), reinterpret_cast<const void*>(data), elements.size()))
        return 0;
    uintptr_t metaClass = 0;
    int added = 0;
    for (int32_t i = 0; i < num; ++i)
    {
        uintptr_t key;
        int32_t value;
        memcpy(&key, &elements[i * 0x18], sizeof(key));
        memcpy(&value, &elements[i * 0x18 + 8], sizeof(value));
        if (!LooksLikePointer(key) || value < 0 || value > 4096)
            continue;
        uintptr_t keyClass = ReadPtr(key + kUObjectClass);  // UClass's class: the same for every UClass
        if (!LooksLikePointer(keyClass) || (metaClass && keyClass != metaClass))
            continue;
        std::string name = ObjectName(key);
        if (name.empty())
            continue;
        metaClass = keyClass;
        g_classes[name] = key;
        ++added;
    }
    return added;
}

void LoadRegisteredClasses(void* subsystem)
{
    const size_t wrappers[] = { kSubsystemServerWrapper, kSubsystemClientWrapper };
    const size_t registries[] = { 0x1a0, 0x100 };
    for (size_t wrapper : wrappers)
    {
        uintptr_t w = ReadPtr(reinterpret_cast<uintptr_t>(subsystem) + wrapper);
        for (size_t registry : registries)
        {
            uintptr_t r = ReadPtr(w + registry);
            if (!LooksLikePointer(r))
                continue;
            int added = ReadClassMap(r + 0x10);
            if (added > 0)
            {
                TasLog("save states: %d entity classes registered (wrapper +0x%zx, registry +0x%zx)", added,
                       wrapper, registry);
                return;
            }
        }
    }
    TasLog("save states: couldn't find the entity class registry; using classes alive in this match");
}

// Adds the classes of a slot's entities (alive right now).
void AddSlotClasses(uintptr_t slot)
{
    uintptr_t records = ReadPtr(slot + kSlotEntities);
    int32_t num = ReadI32(slot + kSlotEntities + 8, 0);
    for (int32_t i = 0; LooksLikePointer(records) && i < num && i < 4096; ++i)
    {
        uintptr_t cls = ReadPtr(records + i * kEntitySize + 8);
        std::string name = ObjectName(cls);
        if (!name.empty())
            g_classes[name] = cls;
    }
}

// --------------------------------------------------------------------------
// Files
// --------------------------------------------------------------------------

constexpr char kMagic[8] = { 'R', '2', 'T', 'A', 'S', 'S', 'T', '1' };

// The bytes of a .r2state file (kept inside the project file).
std::vector<uint8_t> Serialize(const StateFile& state)
{
    std::vector<uint8_t> out;
    auto put = [&](const void* p, size_t n) {
        out.insert(out.end(), static_cast<const uint8_t*>(p), static_cast<const uint8_t*>(p) + n);
    };
    auto put32 = [&](uint32_t v) { put(&v, 4); };
    put(kMagic, 8);
    put32(1);  // version
    put32(state.buildStamp);
    put32(static_cast<uint32_t>(state.matchFrame));
    put32(static_cast<uint32_t>(kCameraSize));
    put(state.camera, kCameraSize);
    put32(static_cast<uint32_t>(state.entities.size()));
    for (const Entity& e : state.entities)
    {
        put32(static_cast<uint32_t>(e.id));
        put32(static_cast<uint32_t>(e.owner));
        uint16_t length = static_cast<uint16_t>(e.className.size());
        put(&length, 2);
        put(e.className.data(), length);
    }
    put(&state.bits, 8);
    put(state.data.data(), state.data.size());
    return out;
}

bool Parse(const std::vector<uint8_t>& in, StateFile& state, const char** error)
{
    size_t at = 0;
    auto get = [&](void* p, size_t n) {
        if (at + n > in.size())
            return false;
        memcpy(p, &in[at], n);
        at += n;
        return true;
    };
    auto get32 = [&](uint32_t& v) { return get(&v, 4); };
    char magic[8];
    uint32_t version, frame, cameraSize, count;
    if (!get(magic, 8) || memcmp(magic, kMagic, 8) != 0 || !get32(version) || version != 1)
    {
        *error = "not a save state file";
        return false;
    }
    if (!get32(state.buildStamp) || !get32(frame) || !get32(cameraSize) || cameraSize != kCameraSize ||
        !get(state.camera, kCameraSize) || !get32(count) || count > 4096)
    {
        *error = "the file is damaged";
        return false;
    }
    state.matchFrame = static_cast<int32_t>(frame);
    state.entities.resize(count);
    for (Entity& e : state.entities)
    {
        uint32_t id, owner;
        uint16_t length;
        if (!get32(id) || !get32(owner) || !get(&length, 2) || at + length > in.size())
        {
            *error = "the file is damaged";
            return false;
        }
        e.id = static_cast<int32_t>(id);
        e.owner = static_cast<int32_t>(owner);
        e.className.assign(reinterpret_cast<const char*>(&in[at]), length);
        at += length;
    }
    if (!get(&state.bits, 8) || state.bits == 0 || (state.bits + 7) / 8 != in.size() - at)
    {
        *error = "the file is damaged";
        return false;
    }
    state.data.assign(in.begin() + at, in.end());
    if (state.buildStamp != kGameBuildStamp)
    {
        *error = "it was saved on a different game version";
        return false;
    }
    return true;
}

// --------------------------------------------------------------------------
// Slot <-> file
// --------------------------------------------------------------------------

bool ExportSlot(uintptr_t slot, StateFile& state)
{
    uintptr_t writer = ReadPtr(slot);
    if (!writer)
        return false;
    auto getLength = TasReal<uint64_t (*)(uintptr_t)>("snapnet_bitwriter_get_length");
    auto getData = TasReal<const uint8_t* (*)(uintptr_t)>("snapnet_bitwriter_get_data");
    state.buildStamp = kGameBuildStamp;
    state.bits = getLength(writer);
    const uint8_t* data = getData(writer);
    if (!state.bits || !data || state.bits > (64ull << 20))
        return false;
    state.data.resize(static_cast<size_t>((state.bits + 7) / 8));
    if (!TasSafeCopy(state.data.data(), data, state.data.size()) ||
        !TasSafeCopy(state.camera, reinterpret_cast<const void*>(slot + kSlotCamera), kCameraSize))
        return false;
    uintptr_t records = ReadPtr(slot + kSlotEntities);
    int32_t num = ReadI32(slot + kSlotEntities + 8, -1);
    if (num < 0 || num > 4096 || (num > 0 && !records))
        return false;
    state.entities.clear();
    for (int32_t i = 0; i < num; ++i)
    {
        uintptr_t record = records + i * kEntitySize;
        uintptr_t cls = ReadPtr(record + 8);
        Entity e{ ReadI32(record), ReadI32(record + 0x10), ObjectName(cls) };
        if (e.className.empty())
        {
            TasLog("save states: entity %d has an unreadable class", e.id);
            return false;
        }
        g_classes[e.className] = cls;
        state.entities.push_back(e);
    }
    return true;
}

bool ImportSlot(uintptr_t slot, const StateFile& state, const char** error)
{
    // Resolve every class first, so a failure changes nothing.
    std::vector<uintptr_t> classes;
    for (const Entity& e : state.entities)
    {
        auto it = g_classes.find(e.className);
        // A class remembered earlier must still be that class (not freed and
        // reused): handing the game a dead class pointer would crash it.
        if (it != g_classes.end() && ObjectName(it->second) != e.className)
        {
            TasLog("save states: class %s at %p is gone", e.className.c_str(), reinterpret_cast<void*>(it->second));
            g_classes.erase(it);
            it = g_classes.end();
        }
        if (it == g_classes.end())
        {
            TasLog("save states: class %s isn't loaded in this match", e.className.c_str());
            *error = "it needs a character/stage that isn't in this match";
            return false;
        }
        classes.push_back(it->second);
    }

    // State bits, through SnapNet's own bitwriter.
    uintptr_t writer = ReadPtr(slot);
    if (!writer)
    {
        writer = reinterpret_cast<uintptr_t>(TasReal<void* (*)()>("snapnet_bitwriter_create")());
        if (!writer)
        {
            *error = "couldn't create the state buffer";
            return false;
        }
        TasReal<void (*)(uintptr_t, uint64_t)>("snapnet_bitwriter_init_dynamic")(writer, 0);
        *reinterpret_cast<uintptr_t*>(slot) = writer;
    }
    TasReal<void (*)(uintptr_t, uint64_t)>("snapnet_bitwriter_seek")(writer, 0);
    TasReal<void (*)(uintptr_t, uint64_t)>("snapnet_bitwriter_set_length")(writer, 0);
    alignas(8) uint8_t reader[64] = {};
    TasReal<void (*)(void*, const void*, uint64_t)>("snapnet_bitreader_init")(reader, state.data.data(), state.bits);
    if (!TasReal<int (*)(uintptr_t, void*, uint64_t)>("snapnet_bitwriter_copy")(writer, reader, state.bits))
    {
        *error = "couldn't write the state";
        return false;
    }
    TasReal<void (*)(uintptr_t)>("snapnet_bitwriter_flush")(writer);

    memcpy(reinterpret_cast<void*>(slot + kSlotCamera), state.camera, kCameraSize);

    // Entity records. The game frees this array with FMemory::Free, so a
    // bigger one comes from the game's allocator.
    int32_t count = static_cast<int32_t>(state.entities.size());
    auto data = reinterpret_cast<uintptr_t*>(slot + kSlotEntities);
    auto num = reinterpret_cast<int32_t*>(slot + kSlotEntities + 8);
    auto max = reinterpret_cast<int32_t*>(slot + kSlotEntities + 12);
    if (count > *max)
    {
        void* bigger = GameMalloc(static_cast<size_t>(count) * kEntitySize);
        if (!bigger)
        {
            *error = "out of memory";
            return false;
        }
        GameFree(reinterpret_cast<void*>(*data));
        *data = reinterpret_cast<uintptr_t>(bigger);
        *max = count;
    }
    for (int32_t i = 0; i < count; ++i)
    {
        uint8_t record[kEntitySize] = {};
        memcpy(record, &state.entities[i].id, 4);
        memcpy(record + 8, &classes[i], 8);
        memcpy(record + 0x10, &state.entities[i].owner, 4);
        memcpy(reinterpret_cast<void*>(*data + i * kEntitySize), record, kEntitySize);
    }
    *num = count;
    return true;
}

// The module a code address belongs to (null if none).
HMODULE ModuleOf(uintptr_t address)
{
    HMODULE module = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       reinterpret_cast<LPCWSTR>(address), &module);
    return module;
}

// snapnet_client_send_reliable_message only queues the message on the
// client's transport (client+0x778). The transport is flushed by
// snapnet_client_run_input after it sends an input update, which it only
// does when it samples an input frame, so while paused the message would
// wait for the next frame advance. Flushing now gets it to the server's next
// snapnet_server_run, which hands reliable messages to the game whether or
// not it ticks: saving and loading work while paused. The flush is the
// transport's vtable+0x18 on transport+0x10 (SnapNetCore 0x18009c010),
// checked to be SnapNet code before it's called.
void FlushClient(void* client)
{
    constexpr size_t kClientTransport = 0x778;
    uintptr_t transport = ReadPtr(reinterpret_cast<uintptr_t>(client) + kClientTransport);
    uintptr_t vtable = transport ? ReadPtr(transport + 0x10) : 0;
    uintptr_t flush = vtable ? ReadPtr(vtable + 0x18) : 0;
    HMODULE snapnet = ModuleOf(reinterpret_cast<uintptr_t>(TasRealExport("snapnet_client_run_input")));
    if (!flush || !snapnet || ModuleOf(flush) != snapnet)
    {
        TasLog("save states: couldn't find the client transport's flush; the game sends it on the next frame");
        return;
    }
    reinterpret_cast<void (*)(uintptr_t)>(flush)(transport + 0x10);
}

bool SendMessage(void* client, int type, uint8_t payload)
{
    if (!client || type < 0)
        return false;
    bool sent = TasReal<uint64_t (*)(void*, int, int, const void*, uint64_t)>("snapnet_client_send_reliable_message")(
                    client, 0, type, &payload, 1) != 0;
    if (sent)
        FlushClient(client);
    return sent;
}

std::string Narrow(const std::wstring& text)
{
    std::string out;
    for (wchar_t c : text)
        out += c < 128 ? static_cast<char>(c) : '?';
    return out;
}

}  // namespace

// ----------------------------------------------------------------------------

void OnBitwriterCreated(void** returnAddressSlot)
{
    auto slotAddress = reinterpret_cast<uintptr_t>(returnAddressSlot);
    if (reinterpret_cast<uintptr_t>(*returnAddressSlot) != Game(kRvaSaveStateCreateReturn))
        return;
    uintptr_t registry = ReadPtr(slotAddress + kFrameRegistry);
    uintptr_t slot = ReadPtr(slotAddress + kFrameSlot);
    uintptr_t slots = ReadPtr(registry + kRegistrySlots);
    if (!slots || slot < slots || slot >= slots + kSlotCount * kSlotSize || (slot - slots) % kSlotSize)
    {
        TasLog("save states: SaveState frame didn't match (registry %p, slot %p)", reinterpret_cast<void*>(registry),
               reinterpret_cast<void*>(slot));
        return;
    }
    g_capturedRegistry = registry;
    int serverFrame = TasServerFrame();
    g_capturedMatchFrame = MatchFrame(serverFrame);
    g_capturedSlot = slot;
}

void OnBitreaderCreated(void** returnAddressSlot)
{
    if (reinterpret_cast<uintptr_t>(*returnAddressSlot) != Game(kRvaLoadStateCreateReturn))
        return;
    int frame = g_loadMatchFrame.exchange(kNoFrame);
    int serverFrame = TasServerFrame();
    if (frame == kNoFrame || serverFrame < 0)
        return;
    g_frameOffset = serverFrame - frame;
    TasLog("save states: loading; match frame is now %d (server frame %d)", frame, serverFrame);
    project::OnStateLoaded(frame);
    playback::OnStateLoaded(frame);
}

int MatchFrame(int serverFrame)
{
    return serverFrame < 0 || !g_inGameplay ? -1 : serverFrame - g_frameOffset;
}

bool InGameplay()
{
    return g_inGameplay;
}

void ResetMatchFrame()
{
    g_frameOffset = 0;
    g_loadMatchFrame = kNoFrame;
    g_classesStale = true;
    g_inGameplay = false;
}

void StartGameplay(int serverFrame)
{
    g_frameOffset = serverFrame;
    g_loadMatchFrame = kNoFrame;
    g_classesStale = true;
    g_inGameplay = true;
}

void EndGameplay()
{
    g_inGameplay = false;
}

void OnGameThread(void* client, void* subsystem, int saveStateMessageType, int serverFrame)
{
    (void)serverFrame;  // frames are read where the game saves/loads instead
    EnsureInit();

    switch (g_phase)
    {
    case Phase::WaitSaveForFile:
    case Phase::WaitSaveForLoad:
    {
        uintptr_t slot = g_capturedSlot.exchange(0);
        if (!slot)
        {
            if (--g_waitFrames <= 0)
            {
                if (g_savingAnchor)
                    g_anchorRetryFrame = MatchFrame(TasServerFrame()) + project::kAnchorInterval;
                else
                    SetMessage("%s failed: the game didn't save",
                               g_phase == Phase::WaitSaveForFile ? "Save" : "Load");
                g_phase = Phase::Idle;
            }
            return;
        }
        uintptr_t registry = g_capturedRegistry;
        if (g_classesStale.exchange(false) || registry != g_classesRegistry)  // new match: classes may differ
        {
            g_classes.clear();
            g_classesRegistry = registry;
            if (subsystem)
                LoadRegisteredClasses(subsystem);
        }
        AddSlotClasses(slot);

        if (g_phase == Phase::WaitSaveForFile)
        {
            g_phase = Phase::Idle;
            StateFile state;
            state.matchFrame = g_capturedMatchFrame;
            if (!ExportSlot(slot, state))
            {
                if (g_savingAnchor)
                    g_anchorRetryFrame = state.matchFrame + project::kAnchorInterval;
                else
                    SetMessage("Save failed: couldn't read the game's save");
                return;
            }
            std::vector<uint8_t> bytes = Serialize(state);
            if (g_savingAnchor)
            {
                project::AddAnchor(state.matchFrame, std::move(bytes));
                return;
            }
            bool classic = project::GetWorkflow() == project::Workflow::Classic;
            SYSTEMTIME now;
            GetLocalTime(&now);
            wchar_t name[64];
            for (int attempt = 1;  // two in one second
                 attempt == 1 || (classic ? project::HasState(name) : project::HasBranch(name)); ++attempt)
                swprintf_s(name, attempt == 1 ? L"%04d%02d%02d-%02d%02d%02d_f%d" : L"%04d%02d%02d-%02d%02d%02d_f%d-%d",
                           now.wYear, now.wMonth, now.wDay, now.wHour, now.wMinute, now.wSecond, state.matchFrame,
                           attempt);
            if (classic)
            {
                project::SaveState(name, std::move(bytes), state.matchFrame);
                SetMessage("Saved a new state at frame %d", state.matchFrame);
            }
            else
            {
                project::SaveBranch(name, std::move(bytes), state.matchFrame);
                SetMessage("New branch %d at frame %d", project::BranchCount(), state.matchFrame);
            }
            return;
        }

        g_phase = Phase::Idle;
        const char* error = nullptr;
        if (!ImportSlot(slot, g_pendingLoad, &error))
        {
            SetMessage("Load failed: %s", error);
            return;
        }
        g_loadMatchFrame = g_pendingLoad.matchFrame;
        if (!SendMessage(client, saveStateMessageType, kMessageLoad))
        {
            g_loadMatchFrame = kNoFrame;
            SetMessage("Load failed: couldn't send the load");
            return;
        }
        SetMessage("Loaded %s", Narrow(g_pendingLoadName).c_str());
        return;
    }
    case Phase::Idle:
        break;
    }

    int request = g_request.exchange(kNoRequest);
    if (!request)
    {
        // Nothing asked for: an automatic save state, if the match follows
        // the movie and it's been a while (quietly; a failure waits a bit).
        int frame = MatchFrame(serverFrame);
        const char* why = nullptr;
        if (saveStateMessageType < 0 || !client || frame < g_anchorRetryFrame || !project::WantsAnchor(frame) ||
            !TasGameBuildKnown() || !TasMatchRunning(&why))
            return;
        g_capturedSlot = 0;
        if (!SendMessage(client, saveStateMessageType, kMessageSave))
        {
            g_anchorRetryFrame = frame + project::kAnchorInterval;
            return;
        }
        g_savingAnchor = true;
        g_phase = Phase::WaitSaveForFile;
        g_waitFrames = 120;
        return;
    }
    if (saveStateMessageType < 0 || !client)
    {
        SetMessage("No match running");
        return;
    }
    if (!TasGameBuildKnown())
    {
        SetMessage("Save states are off: this game version needs a tool update");
        return;
    }
    const char* notRunning = nullptr;
    if (!TasMatchRunning(&notRunning))
    {
        SetMessage("%s", notRunning);
        return;
    }
    if (request == kLoadBranch || request == kLoadAnchor)
    {
        std::wstring name;
        std::vector<uint8_t> bytes;
        const char* error = nullptr;
        // The project remembers what's loading and applies it (a branch
        // becomes the movie) once the game loads it.
        bool classic = project::GetWorkflow() == project::Workflow::Classic;
        bool ok = request == kLoadAnchor ? project::PrepareAnchorLoad(g_requestFrame, bytes, &error)
                  : classic              ? project::PrepareStateLoad(g_requestIndex, bytes, name, &error)
                                         : project::PrepareBranchLoad(g_requestIndex, bytes, name, &error);
        if (!ok)
        {
            SetMessage("Can't load it: %s", error);
            return;
        }
        wchar_t text[48];
        int index = (g_requestIndex < 0 ? Selected() : g_requestIndex.load()) + 1;
        if (request == kLoadAnchor)
            swprintf_s(text, L"the save state at frame %d", g_requestFrame.load());
        else
            swprintf_s(text, classic ? L"state %d" : L"branch %d", index);
        name = text;
        g_pendingLoad = StateFile{};
        if (!Parse(bytes, g_pendingLoad, &error))
        {
            SetMessage("Load failed: %s", error);
            return;
        }
        g_pendingLoadName = name;
    }
    // Both start with a fresh game save into slot 0: saving writes it to a
    // file; loading uses it to find the registry and this match's classes,
    // then overwrites the slot with the file.
    g_capturedSlot = 0;
    if (!SendMessage(client, saveStateMessageType, kMessageSave))
    {
        SetMessage("Couldn't send the save");
        return;
    }
    g_savingAnchor = false;
    g_phase = request == kSaveBranch ? Phase::WaitSaveForFile : Phase::WaitSaveForLoad;
    g_waitFrames = 120;
}

// Refused right away outside a running match (main menu, character select,
// loading, results); the game thread checks again before acting.
bool MatchRunningNow()
{
    const char* why = nullptr;
    if (TasMatchRunning(&why))
        return true;
    SetMessage("%s", why);
    return false;
}

void RequestSave()
{
    if (MatchRunningNow())
        g_request = kSaveBranch;
}

void RequestLoad(int index)
{
    if (!MatchRunningNow())
        return;
    g_requestIndex = index;
    g_request = kLoadBranch;
}

void RequestLoadAnchor(int frame)
{
    if (!MatchRunningNow())
        return;
    g_requestFrame = frame;
    g_request = kLoadAnchor;
}

bool Classic()
{
    return project::GetWorkflow() == project::Workflow::Classic;
}

int Count()
{
    return Classic() ? project::StateCount() : project::BranchCount();
}

int Selected()
{
    return Classic() ? project::SelectedState() : project::SelectedBranch();
}

void SelectRelative(int delta)
{
    if (Classic())
        project::SelectStateRelative(delta);
    else
        project::SelectBranchRelative(delta);
}

bool Label(int index, char* out, size_t size)
{
    return Classic() ? project::StateLabel(index, out, size) : project::BranchLabel(index, out, size);
}

void LastMessage(char* out, size_t size)
{
    EnsureInit();
    EnterCriticalSection(&g_lock);
    strcpy_s(out, size, g_message);
    LeaveCriticalSection(&g_lock);
}

}  // namespace states
