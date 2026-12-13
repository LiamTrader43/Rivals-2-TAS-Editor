// TAS projects (.r2m). See project.h for the behaviour and file layout.

#include "project.h"

#define NOMINMAX
#include <windows.h>
#include <shlobj.h>

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstring>

#include "inputs.h"
#include "shared.h"

namespace project
{
namespace
{

constexpr char kMagic[8] = { 'R', '2', 'M', 'P', 'R', 'O', 'J', '1' };
constexpr uint32_t kVersion = 2;
constexpr char kStateMagic[8] = { 'R', '2', 'T', 'A', 'S', 'S', 'T', '1' };  // .r2state files
constexpr size_t kStateFrameOffset = 16;  // .r2state: magic, version, build stamp, then the match frame

constexpr int kPlayers = 4;
constexpr size_t kInputBytes = 30;  // inputs are 147 bits
constexpr int kMaxFrames = 2000000;  // over 9 hours at 60 fps
constexpr DWORD kAutosaveMs = 5000;

struct PlayerInput
{
    uint16_t bits = 0;  // 0: no input recorded
    uint8_t data[kInputBytes] = {};
};

bool Same(const PlayerInput& a, const PlayerInput& b)
{
    return a.bits == b.bits && memcmp(a.data, b.data, (a.bits + 7) / 8) == 0;
}

struct FrameInput
{
    PlayerInput players[kPlayers];
};

using InputLog = std::vector<FrameInput>;

struct State
{
    std::wstring name;
    std::vector<uint8_t> data;  // the .r2state bytes
    int frame = -1;             // the match frame it was saved at
    std::vector<uint8_t> inputs;  // encoded input log up to `frame`; empty: none (imported)
};

struct Contents
{
    std::vector<State> states;
    int selected = -1;
    InputLog movie;
    bool readOnly = false;
};

// A load PrepareLoad checked, applied when the game's LoadState runs.
struct PendingLoad
{
    bool valid = false;
    bool hasInputs = false;
    int frame = -1;
    InputLog inputs;
};

CRITICAL_SECTION g_lock;  // everything below
std::wstring g_path;
Contents g_project;
bool g_dirty = false;
InputLog g_timeline;   // the current match's inputs, from its start or the loaded state
bool g_onMovie = false;  // the current match is on the movie's timeline
PendingLoad g_pendingLoad;
// Playing a branch (PrepareBranch): read-only plays this state's inputs
// instead of the movie, which is left alone. Armed until the start state's
// load is prepared, then active until another load, a mode switch, a new
// match or another project.
InputLog g_branch;
bool g_branchArmed = false;
bool g_branchActive = false;
char g_message[200] = "";
// Bumped when the state list or the movie changes; the timeline tree is
// rebuilt from them.
uint64_t g_statesVersion = 1;
uint64_t g_movieVersion = 1;

CRITICAL_SECTION g_writeLock;  // one file write at a time
HANDLE g_saveNow = nullptr;    // wakes the background thread

void EnsureInit()
{
    static INIT_ONCE once = INIT_ONCE_STATIC_INIT;
    InitOnceExecuteOnce(
        &once, [](PINIT_ONCE, PVOID, PVOID*) -> BOOL {
            InitializeCriticalSection(&g_lock);
            InitializeCriticalSection(&g_writeLock);
            g_saveNow = CreateEventW(nullptr, FALSE, FALSE, nullptr);
            return TRUE;
        },
        nullptr, nullptr);
}

struct Lock
{
    Lock() { EnsureInit(); EnterCriticalSection(&g_lock); }
    ~Lock() { LeaveCriticalSection(&g_lock); }
};

std::string Narrow(const std::wstring& text)
{
    if (text.empty())
        return {};
    int size = WideCharToMultiByte(CP_UTF8, 0, text.c_str(), -1, nullptr, 0, nullptr, nullptr);
    std::string out(size > 0 ? size - 1 : 0, '\0');
    if (size > 1)
        WideCharToMultiByte(CP_UTF8, 0, text.c_str(), -1, &out[0], size, nullptr, nullptr);
    return out;
}

std::wstring FileName(const std::wstring& path, bool withExtension)
{
    size_t slash = path.find_last_of(L"\\/");
    std::wstring name = slash == std::wstring::npos ? path : path.substr(slash + 1);
    size_t dot = name.find_last_of(L'.');
    if (!withExtension && dot != std::wstring::npos && dot > 0)
        name.resize(dot);
    return name;
}

void SetMessage(const char* format, ...)
{
    char text[sizeof(g_message)];
    va_list args;
    va_start(args, format);
    vsnprintf(text, sizeof(text), format, args);
    va_end(args);
    {
        Lock lock;
        strcpy_s(g_message, text);
    }
    TasLog("project: %s", text);
}

// --------------------------------------------------------------------------
// Files
// --------------------------------------------------------------------------

std::wstring LocalFolder()
{
    wchar_t base[MAX_PATH] = L".";
    GetEnvironmentVariableW(L"LOCALAPPDATA", base, MAX_PATH);
    std::wstring dir = std::wstring(base) + L"\\Rivals2TAS";
    CreateDirectoryW(dir.c_str(), nullptr);
    return dir;
}

std::wstring DefaultFolder()
{
    std::wstring dir;
    PWSTR documents = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Documents, 0, nullptr, &documents)))
        dir = documents;
    CoTaskMemFree(documents);
    if (dir.empty())
        dir = LocalFolder();
    dir += L"\\Rivals 2 TAS";
    CreateDirectoryW(dir.c_str(), nullptr);
    return dir;
}

std::wstring LastProjectFile()
{
    return LocalFolder() + L"\\last_project.txt";
}

bool ReadWhole(const std::wstring& path, std::vector<uint8_t>& out)
{
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (file == INVALID_HANDLE_VALUE)
        return false;
    LARGE_INTEGER size{};
    bool ok = GetFileSizeEx(file, &size) && size.QuadPart < (1ll << 30);
    if (ok)
    {
        out.resize(static_cast<size_t>(size.QuadPart));
        DWORD read = 0;
        ok = out.empty() || (::ReadFile(file, out.data(), static_cast<DWORD>(out.size()), &read, nullptr) &&
                             read == out.size());
    }
    CloseHandle(file);
    return ok;
}

// Writes next to the file, then swaps it in, so a crash mid-write never
// leaves a half-written project.
bool WriteWhole(const std::wstring& path, const std::vector<uint8_t>& data, DWORD* error)
{
    std::wstring temp = path + L".saving";
    HANDLE file = CreateFileW(temp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE)
    {
        *error = GetLastError();
        return false;
    }
    DWORD written = 0;
    bool ok = ::WriteFile(file, data.data(), static_cast<DWORD>(data.size()), &written, nullptr) &&
              written == data.size() && FlushFileBuffers(file);
    *error = ok ? 0 : GetLastError();
    CloseHandle(file);
    if (ok && !MoveFileExW(temp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
    {
        *error = GetLastError();
        ok = false;
    }
    if (!ok)
        DeleteFileW(temp.c_str());
    return ok;
}

void Remember(const std::wstring& path)
{
    std::vector<uint8_t> bytes(reinterpret_cast<const uint8_t*>(path.data()),
                               reinterpret_cast<const uint8_t*>(path.data() + path.size()));
    DWORD error = 0;
    WriteWhole(LastProjectFile(), bytes, &error);
}

std::wstring Remembered()
{
    std::vector<uint8_t> bytes;
    if (!ReadWhole(LastProjectFile(), bytes) || bytes.size() % 2)
        return {};
    return std::wstring(reinterpret_cast<const wchar_t*>(bytes.data()), bytes.size() / 2);
}

// --------------------------------------------------------------------------
// Input logs
// --------------------------------------------------------------------------

// Each frame stores only the players whose input changed from the frame
// before, so a held or idle input costs one byte a frame.
std::vector<uint8_t> EncodeLog(const InputLog& log, size_t frames)
{
    frames = std::min(frames, log.size());
    std::vector<uint8_t> out;
    auto put = [&](const void* p, size_t n) {
        out.insert(out.end(), static_cast<const uint8_t*>(p), static_cast<const uint8_t*>(p) + n);
    };
    uint32_t count = static_cast<uint32_t>(frames);
    uint8_t players = kPlayers;
    put(&count, 4);
    put(&players, 1);
    PlayerInput previous[kPlayers];
    for (size_t f = 0; f < frames; ++f)
    {
        uint8_t changed = 0;
        for (int p = 0; p < kPlayers; ++p)
            if (!Same(log[f].players[p], previous[p]))
                changed |= 1 << p;
        put(&changed, 1);
        for (int p = 0; p < kPlayers; ++p)
        {
            if (!(changed & (1 << p)))
                continue;
            const PlayerInput& input = log[f].players[p];
            put(&input.bits, 2);
            put(input.data, (input.bits + 7) / 8);
            previous[p] = input;
        }
    }
    return out;
}

bool DecodeLog(const uint8_t* in, size_t size, InputLog& log)
{
    size_t at = 0;
    auto get = [&](void* p, size_t n) {
        if (n > size - at)
            return false;
        memcpy(p, in + at, n);
        at += n;
        return true;
    };
    uint32_t frames = 0;
    uint8_t players = 0;
    // Each frame takes at least a byte, so a damaged count can't allocate
    // more than the data could hold.
    if (!get(&frames, 4) || !get(&players, 1) || frames > kMaxFrames || frames > size - at || players != kPlayers)
        return false;
    log.assign(frames, FrameInput{});
    PlayerInput previous[kPlayers];
    for (FrameInput& frame : log)
    {
        uint8_t changed = 0;
        if (!get(&changed, 1))
            return false;
        for (int p = 0; p < kPlayers; ++p)
        {
            if (changed & (1 << p))
            {
                PlayerInput input;
                if (!get(&input.bits, 2) || input.bits > kInputBytes * 8 || !get(input.data, (input.bits + 7) / 8))
                    return false;
                previous[p] = input;
            }
            frame.players[p] = previous[p];
        }
    }
    return true;
}

// Records one player's input at `frame`: anything after it belongs to another
// timeline and is dropped. Returns true if the log changed.
bool Put(InputLog& log, size_t frame, int player, const PlayerInput& input)
{
    bool changed = false;
    if (frame + 1 < log.size())
    {
        log.resize(frame + 1);
        changed = true;
    }
    else if (frame >= log.size())
    {
        log.resize(frame + 1);
        changed = true;
    }
    if (!Same(log[frame].players[player], input))
    {
        log[frame].players[player] = input;
        changed = true;
    }
    return changed;
}

InputLog Prefix(const InputLog& log, int frame)
{
    InputLog out(log.begin(), log.begin() + std::min<size_t>(log.size(), static_cast<size_t>(frame) + 1));
    out.resize(static_cast<size_t>(frame) + 1);
    return out;
}

// The match frame a .r2state was saved at, or -1.
int StateFileFrame(const std::vector<uint8_t>& data)
{
    int32_t frame = -1;
    if (data.size() >= kStateFrameOffset + 4 && memcmp(data.data(), kStateMagic, 8) == 0)
        memcpy(&frame, &data[kStateFrameOffset], 4);
    return frame;
}

// --------------------------------------------------------------------------
// Serialization
// --------------------------------------------------------------------------

std::vector<uint8_t> Serialize(const Contents& project)
{
    std::vector<uint8_t> out;
    auto put = [&](const void* p, size_t n) {
        out.insert(out.end(), static_cast<const uint8_t*>(p), static_cast<const uint8_t*>(p) + n);
    };
    auto put16 = [&](uint16_t v) { put(&v, 2); };
    auto put32 = [&](uint32_t v) { put(&v, 4); };
    // Chunk size is patched in once the payload is written.
    auto begin = [&](const char* tag) {
        put(tag, 4);
        put32(0);
        return out.size();
    };
    auto end = [&](size_t start) {
        uint32_t size = static_cast<uint32_t>(out.size() - start);
        memcpy(&out[start - 4], &size, 4);
    };

    put(kMagic, 8);
    put32(kVersion);

    for (const State& state : project.states)
    {
        size_t chunk = begin("STAT");
        put16(static_cast<uint16_t>(state.name.size()));
        put(state.name.data(), state.name.size() * sizeof(wchar_t));
        put32(static_cast<uint32_t>(state.data.size()));
        put(state.data.data(), state.data.size());
        put32(static_cast<uint32_t>(state.frame));
        put32(static_cast<uint32_t>(state.inputs.size()));
        put(state.inputs.data(), state.inputs.size());
        end(chunk);
    }

    size_t chunk = begin("SELS");
    put32(static_cast<uint32_t>(project.selected));
    end(chunk);

    chunk = begin("MODE");
    put32(project.readOnly ? 1 : 0);
    end(chunk);

    chunk = begin("INPT");
    std::vector<uint8_t> movie = EncodeLog(project.movie, project.movie.size());
    put(movie.data(), movie.size());
    end(chunk);
    return out;
}

bool Parse(const std::vector<uint8_t>& in, Contents& project, const char** error)
{
    size_t at = 0;
    auto get = [&](void* p, size_t n) {
        if (n > in.size() - at)
            return false;
        memcpy(p, &in[at], n);
        at += n;
        return true;
    };
    char magic[8];
    uint32_t version = 0;
    if (!get(magic, 8) || memcmp(magic, kMagic, 8) != 0 || !get(&version, 4))
    {
        *error = "not a TAS project file";
        return false;
    }
    if (version < 1 || version > kVersion)
    {
        *error = "it was made by a newer version of the TAS tool";
        return false;
    }
    *error = "the file is damaged";
    while (at < in.size())
    {
        char tag[4];
        uint32_t size = 0;
        if (!get(tag, 4) || !get(&size, 4) || size > in.size() - at)
            return false;
        size_t end = at + size;
        if (memcmp(tag, "STAT", 4) == 0)
        {
            State state;
            uint16_t length = 0;
            uint32_t bytes = 0;
            if (!get(&length, 2))
                return false;
            state.name.resize(length);
            if (!get(&state.name[0], length * sizeof(wchar_t)) || !get(&bytes, 4) || at > end || bytes > end - at)
                return false;
            state.data.assign(in.begin() + at, in.begin() + at + bytes);
            at += bytes;
            if (version >= 2)
            {
                uint32_t frame = 0, inputs = 0;
                if (!get(&frame, 4) || !get(&inputs, 4) || at > end || inputs > end - at)
                    return false;
                state.frame = static_cast<int>(frame);
                state.inputs.assign(in.begin() + at, in.begin() + at + inputs);
                at += inputs;
                InputLog check;
                if (!state.inputs.empty() && !DecodeLog(state.inputs.data(), state.inputs.size(), check))
                    return false;
            }
            else
            {
                state.frame = StateFileFrame(state.data);
            }
            project.states.push_back(std::move(state));
        }
        else if (memcmp(tag, "SELS", 4) == 0)
        {
            uint32_t selected = 0;
            if (!get(&selected, 4))
                return false;
            project.selected = static_cast<int>(selected);
        }
        else if (memcmp(tag, "MODE", 4) == 0)
        {
            uint32_t mode = 0;
            if (!get(&mode, 4))
                return false;
            project.readOnly = mode == 1;
        }
        else if (memcmp(tag, "INPT", 4) == 0)
        {
            if (!DecodeLog(&in[at], end - at, project.movie))
                return false;
            at = end;
        }
        if (at > end)
            return false;
        at = end;  // also skips chunks this version doesn't know
    }
    // Version 1 states had no inputs of their own: give each the movie up to
    // its frame.
    if (version == 1)
        for (State& state : project.states)
            if (state.frame >= 0)
                state.inputs = EncodeLog(project.movie, static_cast<size_t>(state.frame) + 1);
    if (project.selected < -1 || project.selected >= static_cast<int>(project.states.size()))
        project.selected = static_cast<int>(project.states.size()) - 1;
    *error = nullptr;
    return true;
}

// --------------------------------------------------------------------------
// Movie bookkeeping (call with g_lock held)
// --------------------------------------------------------------------------

bool WritingLocked()
{
    return !g_project.readOnly && g_onMovie;
}

// The match is (now) on the movie's timeline: in read+write, the movie
// continues from what the match has played.
void JoinMovieLocked()
{
    g_onMovie = true;
    if (!g_project.readOnly)
    {
        g_project.movie = g_timeline;
        g_dirty = true;
        ++g_movieVersion;
    }
}

// Switches to another project (already read), saving the current one first.
// The current match stays as it is; it's on the new project's movie only if
// that movie is empty.
void SwitchTo(const std::wstring& path, Contents contents)
{
    SaveNow();
    {
        Lock lock;
        g_path = path;
        g_project = std::move(contents);
        g_dirty = false;
        g_pendingLoad = PendingLoad{};
        g_onMovie = false;
        g_branchArmed = g_branchActive = false;
        ++g_statesVersion;
        ++g_movieVersion;
        if (g_project.movie.empty())
            JoinMovieLocked();
    }
    Remember(path);
}

DWORD WINAPI Worker(LPVOID)
{
    // The last project, else Documents\Rivals 2 TAS\Untitled.r2m (written
    // once there's something in it).
    std::wstring path = Remembered();
    if (path.empty() || GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES)
        path = DefaultFolder() + L"\\Untitled.r2m";
    if (GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES || !Open(path))
    {
        Lock lock;
        if (g_path.empty())
        {
            g_path = path;
            g_project = Contents{};
            g_onMovie = true;
            g_dirty = false;
        }
    }
    TasLog("project: %s", Narrow(Path()).c_str());

    for (;;)
    {
        WaitForSingleObject(g_saveNow, kAutosaveMs);
        bool dirty;
        {
            Lock lock;
            dirty = g_dirty;
        }
        if (dirty)
            SaveNow();
    }
}

}  // namespace

// ----------------------------------------------------------------------------

void Start()
{
    EnsureInit();
    if (HANDLE thread = CreateThread(nullptr, 0, Worker, nullptr, 0, nullptr))
        CloseHandle(thread);
}

bool New(const std::wstring& path)
{
    SwitchTo(path, Contents{});
    {
        Lock lock;
        g_dirty = true;
    }
    if (!SaveNow())
        return false;
    SetMessage("New project %s", Narrow(FileName(path, true)).c_str());
    return true;
}

bool Open(const std::wstring& path)
{
    std::vector<uint8_t> bytes;
    Contents contents;
    const char* error = nullptr;
    if (!ReadWhole(path, bytes))
    {
        SetMessage("Couldn't open %s (error %lu)", Narrow(FileName(path, true)).c_str(), GetLastError());
        return false;
    }
    if (!Parse(bytes, contents, &error))
    {
        SetMessage("Couldn't open %s: %s", Narrow(FileName(path, true)).c_str(), error);
        return false;
    }
    // A copy as it was when opened, in case a session goes wrong.
    DWORD backupError = 0;
    if (!WriteWhole(path + L".bak", bytes, &backupError))
        TasLog("project: couldn't write the backup (error %lu)", backupError);
    size_t states = contents.states.size(), frames = contents.movie.size();
    SwitchTo(path, std::move(contents));
    SetMessage("Opened %s (%zu states, %zu frames)", Narrow(FileName(path, true)).c_str(), states, frames);
    return true;
}

bool SaveAs(const std::wstring& path)
{
    {
        Lock lock;
        g_path = path;
        g_dirty = true;
    }
    if (!SaveNow())
        return false;
    Remember(path);
    SetMessage("Saved as %s", Narrow(FileName(path, true)).c_str());
    return true;
}

bool SaveNow()
{
    EnsureInit();
    EnterCriticalSection(&g_writeLock);
    std::wstring path;
    std::vector<uint8_t> bytes;
    {
        Lock lock;
        path = g_path;
        if (!path.empty())
            bytes = Serialize(g_project);
        g_dirty = false;
    }
    bool ok = true;
    if (!path.empty())
    {
        DWORD error = 0;
        ok = WriteWhole(path, bytes, &error);
        if (!ok)
        {
            {
                Lock lock;
                if (g_path == path)
                    g_dirty = true;  // try again on the next autosave
            }
            SetMessage("Couldn't save %s (error %lu)", Narrow(FileName(path, true)).c_str(), error);
        }
    }
    LeaveCriticalSection(&g_writeLock);
    return ok;
}

int ImportStates(const std::vector<std::wstring>& files)
{
    int added = 0;
    for (const std::wstring& file : files)
    {
        std::vector<uint8_t> bytes;
        if (!ReadWhole(file, bytes) || bytes.size() < 8 || memcmp(bytes.data(), kStateMagic, 8) != 0)
        {
            SetMessage("%s isn't a save state file", Narrow(FileName(file, true)).c_str());
            continue;
        }
        std::wstring name = FileName(file, false);
        if (HasState(name))
            continue;
        {
            Lock lock;
            State state;
            state.name = name;
            state.frame = StateFileFrame(bytes);
            state.data = std::move(bytes);
            g_project.states.push_back(std::move(state));
            g_project.selected = static_cast<int>(g_project.states.size()) - 1;
            g_dirty = true;
            ++g_statesVersion;
        }
        ++added;
    }
    if (added)
    {
        SetEvent(g_saveNow);
        SetMessage("Added %d save state(s) to the project", added);
    }
    return added;
}

std::wstring Path()
{
    Lock lock;
    return g_path;
}

std::wstring Folder()
{
    std::wstring path = Path();
    size_t slash = path.find_last_of(L"\\/");
    return slash == std::wstring::npos ? DefaultFolder() : path.substr(0, slash);
}

void Describe(char* out, size_t size)
{
    Lock lock;
    if (g_path.empty())
    {
        snprintf(out, size, "Opening project...");
        return;
    }
    snprintf(out, size, "%s: %zu state%s, %zu frames%s", Narrow(FileName(g_path, false)).c_str(),
             g_project.states.size(), g_project.states.size() == 1 ? "" : "s", g_project.movie.size(),
             g_dirty ? " (saving...)" : "");
}

void Message(char* out, size_t size)
{
    Lock lock;
    strcpy_s(out, size, g_message);
}

int StateCount()
{
    Lock lock;
    return static_cast<int>(g_project.states.size());
}

int Selected()
{
    Lock lock;
    return g_project.selected;
}

void SelectRelative(int delta)
{
    Lock lock;
    int count = static_cast<int>(g_project.states.size());
    if (count > 0)
    {
        int selected = g_project.selected < 0 ? 0 : g_project.selected;
        g_project.selected = (selected + delta % count + count) % count;
        g_dirty = true;
    }
}

void Select(int index)
{
    Lock lock;
    if (index >= 0 && index < static_cast<int>(g_project.states.size()) && index != g_project.selected)
    {
        g_project.selected = index;
        g_dirty = true;
    }
}

std::vector<TreeNode> StateTree()
{
    // Encoded input logs are a 5-byte header (frame count, player count),
    // then each frame's bytes, which depend only on that frame and the ones
    // before it. So one history is the start of another exactly when its
    // bytes after the header are a prefix of the other's: no decoding needed.
    static constexpr size_t kHeader = 5;
    auto payloadPrefix = [](const std::vector<uint8_t>& shorter, const std::vector<uint8_t>& longer) {
        return shorter.size() >= kHeader && longer.size() >= shorter.size() &&
               memcmp(shorter.data() + kHeader, longer.data() + kHeader, shorter.size() - kHeader) == 0;
    };

    static std::vector<TreeNode> tree;
    static uint64_t treeStates = 0, treeMovie = 0;
    static ULONGLONG movieChecked = 0;
    Lock lock;
    const std::vector<State>& states = g_project.states;
    bool statesChanged = treeStates != g_statesVersion;
    if (statesChanged)
    {
        treeStates = g_statesVersion;
        tree.assign(states.size(), TreeNode{});
        for (size_t b = 0; b < states.size(); ++b)
        {
            TreeNode& node = tree[b];
            node.index = static_cast<int>(b);
            node.parent = -1;
            node.frame = states[b].frame;
            node.onMovie = false;
            if (states[b].inputs.empty())
                continue;
            for (size_t a = 0; a < states.size(); ++a)
            {
                if (a == b || states[a].inputs.empty() || states[a].frame >= states[b].frame)
                    continue;
                if (node.parent >= 0 && states[node.parent].frame >= states[a].frame)
                    continue;  // keep the latest one
                if (payloadPrefix(states[a].inputs, states[b].inputs))
                    node.parent = static_cast<int>(a);
            }
        }
    }
    // The movie changes every frame while recording, so this is rechecked at
    // most a few times a second.
    ULONGLONG now = GetTickCount64();
    if (statesChanged || (treeMovie != g_movieVersion && now - movieChecked >= 300))
    {
        treeMovie = g_movieVersion;
        movieChecked = now;
        std::vector<uint8_t> movie = EncodeLog(g_project.movie, g_project.movie.size());
        for (TreeNode& node : tree)
        {
            const State& state = states[node.index];
            node.onMovie = !state.inputs.empty() && state.frame >= 0 &&
                           static_cast<size_t>(state.frame) < g_project.movie.size() &&
                           payloadPrefix(state.inputs, movie);
        }
    }
    return tree;
}

std::wstring StateName(int index)
{
    Lock lock;
    return index >= 0 && index < static_cast<int>(g_project.states.size()) ? g_project.states[index].name
                                                                          : std::wstring();
}

bool HasState(const std::wstring& name)
{
    Lock lock;
    for (const State& state : g_project.states)
        if (state.name == name)
            return true;
    return false;
}

bool StateData(int index, std::vector<uint8_t>& data, std::wstring& name)
{
    Lock lock;
    if (index < 0)
        index = g_project.selected;
    if (index < 0 || index >= static_cast<int>(g_project.states.size()))
        return false;
    data = g_project.states[index].data;
    name = g_project.states[index].name;
    return true;
}

void SaveState(const std::wstring& name, std::vector<uint8_t> data, int matchFrame)
{
    {
        Lock lock;
        State state;
        state.name = name;
        state.data = std::move(data);
        state.frame = matchFrame;
        if (matchFrame >= 0)
            state.inputs = EncodeLog(Prefix(g_timeline, matchFrame), static_cast<size_t>(matchFrame) + 1);
        g_project.states.push_back(std::move(state));
        g_project.selected = static_cast<int>(g_project.states.size()) - 1;
        g_dirty = true;
        ++g_statesVersion;
    }
    SetEvent(g_saveNow);  // save states are written right away
}

bool ReadOnly()
{
    Lock lock;
    return g_project.readOnly;
}

void SetReadOnly(bool readOnly)
{
    Lock lock;
    if (g_project.readOnly == readOnly)
        return;
    g_project.readOnly = readOnly;
    g_dirty = true;
    // Read+write on the movie (or the branch being played): the movie
    // continues from the frame the match is at (its later frames are dropped).
    if (!readOnly && g_onMovie)
        JoinMovieLocked();
    g_branchArmed = g_branchActive = false;
}

bool PrepareBranch(int target, int* start, const char** error)
{
    std::vector<TreeNode> tree = StateTree();
    Lock lock;
    g_branchArmed = false;
    if (target < 0 || target >= static_cast<int>(g_project.states.size()) ||
        target >= static_cast<int>(tree.size()))
    {
        *error = "no such state";
        return false;
    }
    const State& state = g_project.states[target];
    if (state.inputs.empty())
    {
        *error = "that state has no inputs of its own (imported)";
        return false;
    }
    // The states before it on its branch, nearest first.
    std::vector<int> ancestors;
    for (int p = tree[target].parent; p >= 0 && ancestors.size() < tree.size(); p = tree[p].parent)
        ancestors.push_back(p);
    if (ancestors.empty())
    {
        *error = "it's the first state on its branch: there's no earlier state to play from";
        return false;
    }
    // From the selected state if it's on the way there, else from the start.
    int selected = g_project.selected;
    *start = std::find(ancestors.begin(), ancestors.end(), selected) != ancestors.end() ? selected
                                                                                          : ancestors.back();
    InputLog branch;
    if (!DecodeLog(state.inputs.data(), state.inputs.size(), branch))
    {
        *error = "its inputs are damaged";
        return false;
    }
    g_branch = std::move(branch);
    g_branchArmed = true;
    return true;
}

bool PlayingBranch()
{
    Lock lock;
    return g_branchActive;
}

int PlaybackFrames()
{
    Lock lock;
    return static_cast<int>((g_branchActive ? g_branch : g_project.movie).size());
}

bool PlaybackInput(int matchFrame, int player, uint8_t* out, size_t size, uint64_t* bits)
{
    Lock lock;
    const InputLog& source = g_branchActive ? g_branch : g_project.movie;
    if (matchFrame < 0 || matchFrame >= static_cast<int>(source.size()) || player < 0 || player >= kPlayers)
        return false;
    const PlayerInput& input = source[matchFrame].players[player];
    size_t bytes = (input.bits + 7) / 8;
    if (!input.bits || bytes > size)
        return false;
    memcpy(out, input.data, bytes);
    *bits = input.bits;
    return true;
}

int MovieFrames()
{
    Lock lock;
    return static_cast<int>(g_project.movie.size());
}

bool MovieInput(int matchFrame, int player, uint8_t* out, size_t size, uint64_t* bits)
{
    Lock lock;
    if (matchFrame < 0 || matchFrame >= static_cast<int>(g_project.movie.size()) || player < 0 ||
        player >= kPlayers)
        return false;
    const PlayerInput& input = g_project.movie[matchFrame].players[player];
    size_t bytes = (input.bits + 7) / 8;
    if (!input.bits || bytes > size)
        return false;
    memcpy(out, input.data, bytes);
    *bits = input.bits;
    return true;
}

uint64_t MovieVersion()
{
    Lock lock;
    return g_movieVersion;
}

bool EditableInput(int frame, int player, uint8_t* out, size_t size, uint64_t* bits)
{
    Lock lock;
    const InputLog& movie = g_project.movie;
    if (frame < 0 || frame >= kMaxFrames || player < 0 || player >= kPlayers || movie.empty())
        return false;
    bool past = frame >= static_cast<int>(movie.size());
    const PlayerInput& input = (past ? movie.back() : movie[frame]).players[player];
    size_t bytes = (input.bits + 7) / 8;
    if (!input.bits || bytes > size)
        return false;
    memcpy(out, input.data, bytes);
    if (past)
        inputs::Neutralize(out);
    *bits = input.bits;
    return true;
}

bool EditMovie(int frame, int player, const uint8_t* bytes, uint64_t bits)
{
    if (frame < 0 || frame >= kMaxFrames || player < 0 || player >= kPlayers || bits == 0 || bits > kInputBytes * 8)
        return false;
    PlayerInput input;
    input.bits = static_cast<uint16_t>(bits);
    memcpy(input.data, bytes, (input.bits + 7) / 8);

    Lock lock;
    InputLog& movie = g_project.movie;
    if (movie.empty())
        return false;
    while (static_cast<int>(movie.size()) <= frame)
    {
        FrameInput next = movie.back();
        for (PlayerInput& p : next.players)
            if (p.bits)
                inputs::Neutralize(p.data);
        movie.push_back(next);
    }
    if (Same(movie[frame].players[player], input))
        return true;
    movie[frame].players[player] = input;
    g_dirty = true;
    ++g_movieVersion;
    // The match already played this frame with what was there before.
    if (g_onMovie && frame < static_cast<int>(g_timeline.size()) &&
        !Same(g_timeline[frame].players[player], input))
        g_onMovie = false;
    return true;
}

int SeekStart(int frame, int* stateFrame)
{
    static constexpr size_t kHeader = 5;  // see StateTree
    Lock lock;
    std::vector<uint8_t> movie = EncodeLog(g_project.movie, g_project.movie.size());
    int best = -1;
    for (size_t i = 0; i < g_project.states.size(); ++i)
    {
        const State& state = g_project.states[i];
        if (state.inputs.empty() || state.frame < 0 || state.frame > frame ||
            static_cast<size_t>(state.frame) >= g_project.movie.size())
            continue;
        if (best >= 0 && g_project.states[best].frame >= state.frame)
            continue;
        if (state.inputs.size() >= kHeader && movie.size() >= state.inputs.size() &&
            memcmp(state.inputs.data() + kHeader, movie.data() + kHeader, state.inputs.size() - kHeader) == 0)
            best = static_cast<int>(i);
    }
    if (best >= 0)
        *stateFrame = g_project.states[best].frame;
    return best;
}

int TimelineFrame()
{
    Lock lock;
    return static_cast<int>(g_timeline.size()) - 1;
}

bool WritingMovie()
{
    Lock lock;
    return WritingLocked();
}

bool OnMovie()
{
    Lock lock;
    return g_onMovie;
}

bool PrepareLoad(int index, const char** error)
{
    Lock lock;
    g_pendingLoad = PendingLoad{};
    // A branch's start state plays that branch; any other load, the movie.
    bool branch = g_branchArmed;
    g_branchArmed = false;
    g_branchActive = false;
    if (index < 0)
        index = g_project.selected;
    if (index < 0 || index >= static_cast<int>(g_project.states.size()))
    {
        *error = "no save state selected";
        return false;
    }
    const State& state = g_project.states[index];
    PendingLoad pending;
    pending.frame = state.frame;
    pending.hasInputs = !state.inputs.empty();
    if (pending.hasInputs && !DecodeLog(state.inputs.data(), state.inputs.size(), pending.inputs))
    {
        *error = "its inputs are damaged";
        return false;
    }
    // Read-only plays the movie (or the branch) on from the state, so the
    // state has to be on it: the inputs that led to it match.
    const InputLog& source = branch ? g_branch : g_project.movie;
    if (g_project.readOnly && pending.hasInputs)
    {
        size_t frames = std::min(pending.inputs.size(), source.size());
        for (size_t f = 0; f < frames; ++f)
            for (int p = 0; p < kPlayers; ++p)
                if (!Same(pending.inputs[f].players[p], source[f].players[p]))
                {
                    *error = branch ? "it isn't on that branch"
                                    : "it isn't on the movie's timeline (switch to read+write to load it)";
                    return false;
                }
    }
    g_branchActive = branch;
    pending.valid = true;
    g_pendingLoad = std::move(pending);
    return true;
}

void OnStateLoaded(int matchFrame)
{
    bool readOnly;
    {
        Lock lock;
        PendingLoad pending = std::move(g_pendingLoad);
        g_pendingLoad = PendingLoad{};
        if (matchFrame < 0)
            return;
        // The match's history is now the state's: its own inputs, or for a
        // state without any (imported), the movie's.
        g_timeline = Prefix(pending.valid && pending.hasInputs ? pending.inputs : g_project.movie, matchFrame);
        readOnly = g_project.readOnly;
        if (!pending.valid)
            return;
        // Read+write: the state's inputs become the movie, and it carries on
        // from here. Read-only: PrepareLoad checked it's on the movie.
        JoinMovieLocked();
    }
    if (!readOnly)
        SetMessage("Recording the movie from frame %d", matchFrame);
}

void OnNewMatch()
{
    bool waiting;
    {
        Lock lock;
        g_timeline.clear();
        g_pendingLoad = PendingLoad{};
        g_onMovie = false;
        g_branchArmed = g_branchActive = false;
        waiting = !g_project.movie.empty();
        if (!waiting)
            JoinMovieLocked();
    }
    if (waiting)
        SetMessage("New match: the movie is left alone until you load one of this project's states");
}

void RecordInput(int matchFrame, int player, const uint8_t* bytes, uint64_t bits)
{
    if (matchFrame < 0 || matchFrame >= kMaxFrames || player < 0 || player >= kPlayers || bits == 0 ||
        bits > kInputBytes * 8)
        return;
    PlayerInput input;
    input.bits = static_cast<uint16_t>(bits);
    memcpy(input.data, bytes, (input.bits + 7) / 8);

    Lock lock;
    size_t frame = static_cast<size_t>(matchFrame);
    Put(g_timeline, frame, player, input);
    if (WritingLocked() && Put(g_project.movie, frame, player, input))
    {
        g_dirty = true;
        ++g_movieVersion;
    }
}

}  // namespace project
