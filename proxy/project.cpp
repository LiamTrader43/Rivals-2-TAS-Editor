// TAS projects (.r2m). See project.h for the behaviour and file layout.

#include "project.h"

#define NOMINMAX
#include <windows.h>
#include <shlobj.h>

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <map>

#include "inputs.h"
#include "shared.h"

namespace project
{
namespace
{

constexpr char kMagic[8] = { 'R', '2', 'M', 'P', 'R', 'O', 'J', '1' };
constexpr uint32_t kVersion = 3;
constexpr char kStateMagic[8] = { 'R', '2', 'T', 'A', 'S', 'S', 'T', '1' };  // .r2state files
constexpr size_t kStateFrameOffset = 16;  // .r2state: magic, version, build stamp, then the match frame

constexpr int kPlayers = 4;
constexpr size_t kInputBytes = 30;  // inputs are 147 bits
constexpr int kMaxFrames = 2000000;  // over 9 hours at 60 fps
constexpr DWORD kAutosaveMs = 5000;
constexpr int kFileAnchorSpacing = 60;  // anchors kept in the file: about one a second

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

// A classic save state.
struct State
{
    std::wstring name;
    std::vector<uint8_t> data;    // the .r2state bytes
    int frame = -1;               // the match frame it was saved at
    std::vector<uint8_t> inputs;  // encoded input log up to `frame`; empty: none
};

// A piano roll branch.
struct Branch
{
    std::wstring name;
    int frame = -1;               // where its save state was made
    std::vector<uint8_t> state;   // the .r2state bytes
    std::vector<uint8_t> inputs;  // its movie, encoded
};

struct Contents
{
    InputLog movie;
    bool readOnly = false;
    Workflow workflow = Workflow::PianoRoll;
    // Classic
    std::vector<State> states;
    int selectedState = -1;
    // Piano roll
    std::map<int, std::vector<uint8_t>> anchors;  // match frame -> .r2state bytes
    std::vector<Branch> branches;
    int selectedBranch = -1;
};

// What a load that's been prepared will apply once the game loads it.
struct PendingLoad
{
    enum class Kind
    {
        None,
        Anchor,  // piano roll
        Branch,  // piano roll
        State,   // classic
    } kind = Kind::None;
    int frame = -1;
    int branch = -1;
    bool hasInputs = false;  // classic: the state has inputs of its own
    InputLog inputs;
};

CRITICAL_SECTION g_lock;  // everything below
std::wstring g_path;
Contents g_project;
bool g_dirty = false;
InputLog g_timeline;     // what the current match has played
bool g_onMovie = false;  // the match follows the movie (project.h)
PendingLoad g_pendingLoad;
// Classic: playing a branch (PrepareBranchPlay) plays this state's inputs
// instead of the movie. Armed until the start state's load is prepared, then
// active until another load, a mode switch, a new match or another project.
InputLog g_branch;
bool g_branchArmed = false;
bool g_branchActive = false;
char g_message[200] = "";
uint64_t g_movieVersion = 1;
uint64_t g_statesVersion = 1;  // classic: the state list changed (the tree is rebuilt)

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

// Classic recording: sets one player's input on a frame; the frames after it
// are a timeline that's no longer being played, so they're dropped. Returns
// true if the log changed.
bool PutTruncate(InputLog& log, size_t frame, int player, const PlayerInput& input)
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

// Sets one player's input on a frame, extending the log if needed and
// keeping the frames after it. Returns true if it changed.
bool Put(InputLog& log, size_t frame, int player, const PlayerInput& input)
{
    if (frame >= log.size())
        log.resize(frame + 1);
    if (Same(log[frame].players[player], input))
        return false;
    log[frame].players[player] = input;
    return true;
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

// The frame count in an encoded input log's header.
int EncodedFrames(const std::vector<uint8_t>& encoded)
{
    uint32_t frames = 0;
    if (encoded.size() >= 4)
        memcpy(&frames, encoded.data(), 4);
    return static_cast<int>(frames);
}

// Encoded logs are a 5-byte header (frame count, player count), then each
// frame's bytes, which depend only on that frame and the ones before it. So
// one log is the start of another exactly when its bytes after the header
// are a prefix of the other's.
bool EncodedPrefix(const std::vector<uint8_t>& shorter, const std::vector<uint8_t>& longer)
{
    constexpr size_t kHeader = 5;
    return shorter.size() >= kHeader && longer.size() >= shorter.size() &&
           memcmp(shorter.data() + kHeader, longer.data() + kHeader, shorter.size() - kHeader) == 0;
}

// The first frame where two logs differ (the shorter one's length if one is
// the start of the other).
int FirstDifference(const InputLog& a, const InputLog& b)
{
    size_t n = std::min(a.size(), b.size());
    for (size_t f = 0; f < n; ++f)
        for (int p = 0; p < kPlayers; ++p)
            if (!Same(a[f].players[p], b[f].players[p]))
                return static_cast<int>(f);
    return static_cast<int>(n);
}

// --------------------------------------------------------------------------
// Movie bookkeeping (call with g_lock held)
// --------------------------------------------------------------------------

void MovieChangedLocked()
{
    g_dirty = true;
    ++g_movieVersion;
}

// Anchors from `frame` on were made with inputs that have now changed.
void DropAnchorsFromLocked(int frame)
{
    auto& anchors = g_project.anchors;
    anchors.erase(anchors.lower_bound(frame), anchors.end());
}

// Classic: the match is (now) on the movie's timeline. In read+write the movie
// becomes what the match has played (its later frames are dropped).
void JoinMovieLocked()
{
    g_onMovie = true;
    if (!g_project.readOnly)
    {
        DropAnchorsFromLocked(FirstDifference(g_project.movie, g_timeline));
        g_project.movie = g_timeline;
        MovieChangedLocked();
    }
}

// True if some branch holds exactly the current movie (or it's empty).
bool MovieInBranchLocked()
{
    if (g_project.movie.empty())
        return true;
    std::vector<uint8_t> movie = EncodeLog(g_project.movie, g_project.movie.size());
    for (const Branch& branch : g_project.branches)
        if (branch.inputs == movie)
            return true;
    return false;
}

std::wstring NowName(int frame)
{
    SYSTEMTIME now;
    GetLocalTime(&now);
    wchar_t name[64];
    swprintf_s(name, L"%04d%02d%02d-%02d%02d%02d_f%d", now.wYear, now.wMonth, now.wDay, now.wHour, now.wMinute,
               now.wSecond, frame);
    return name;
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

    size_t chunk = begin("INPT");
    std::vector<uint8_t> movie = EncodeLog(project.movie, project.movie.size());
    put(movie.data(), movie.size());
    end(chunk);

    chunk = begin("MODE");
    put32(project.readOnly ? 1 : 0);
    end(chunk);

    chunk = begin("FLOW");
    put32(project.workflow == Workflow::Classic ? 0 : 1);
    end(chunk);

    for (const State& state : project.states)
    {
        chunk = begin("STAT");
        put16(static_cast<uint16_t>(state.name.size()));
        put(state.name.data(), state.name.size() * sizeof(wchar_t));
        put32(static_cast<uint32_t>(state.data.size()));
        put(state.data.data(), state.data.size());
        put32(static_cast<uint32_t>(state.frame));
        put32(static_cast<uint32_t>(state.inputs.size()));
        put(state.inputs.data(), state.inputs.size());
        end(chunk);
    }

    chunk = begin("SELS");
    put32(static_cast<uint32_t>(project.selectedState));
    end(chunk);

    // About one anchor a second goes in the file; the rest are remade as the
    // movie plays.
    int last = -kFileAnchorSpacing;
    for (const auto& [frame, state] : project.anchors)
    {
        if (frame - last < kFileAnchorSpacing)
            continue;
        last = frame;
        chunk = begin("ANCH");
        put32(static_cast<uint32_t>(frame));
        put(state.data(), state.size());
        end(chunk);
    }

    for (const Branch& branch : project.branches)
    {
        chunk = begin("BRCH");
        put16(static_cast<uint16_t>(branch.name.size()));
        put(branch.name.data(), branch.name.size() * sizeof(wchar_t));
        put32(static_cast<uint32_t>(branch.frame));
        put32(static_cast<uint32_t>(branch.state.size()));
        put(branch.state.data(), branch.state.size());
        put32(static_cast<uint32_t>(branch.inputs.size()));
        put(branch.inputs.data(), branch.inputs.size());
        end(chunk);
    }

    chunk = begin("SELB");
    put32(static_cast<uint32_t>(project.selectedBranch));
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
    // Versions 1 and 2 were classic only.
    project.workflow = version <= 2 ? Workflow::Classic : Workflow::PianoRoll;
    while (at < in.size())
    {
        char tag[4];
        uint32_t size = 0;
        if (!get(tag, 4) || !get(&size, 4) || size > in.size() - at)
            return false;
        size_t end = at + size;
        auto bytesUntilEnd = [&](std::vector<uint8_t>& out, uint32_t count) {
            if (at > end || count > end - at)
                return false;
            out.assign(in.begin() + at, in.begin() + at + count);
            at += count;
            return true;
        };
        if (memcmp(tag, "INPT", 4) == 0)
        {
            if (!DecodeLog(&in[at], end - at, project.movie))
                return false;
            at = end;
        }
        else if (memcmp(tag, "ANCH", 4) == 0 && version >= 3)
        {
            uint32_t frame = 0;
            std::vector<uint8_t> state;
            if (!get(&frame, 4) || !bytesUntilEnd(state, static_cast<uint32_t>(end - at)))
                return false;
            project.anchors[static_cast<int>(frame)] = std::move(state);
        }
        else if (memcmp(tag, "BRCH", 4) == 0 && version >= 3)
        {
            Branch branch;
            uint16_t length = 0;
            uint32_t frame = 0, bytes = 0;
            if (!get(&length, 2))
                return false;
            branch.name.resize(length);
            if (!get(&branch.name[0], length * sizeof(wchar_t)) || !get(&frame, 4) || !get(&bytes, 4) ||
                !bytesUntilEnd(branch.state, bytes) || !get(&bytes, 4) || !bytesUntilEnd(branch.inputs, bytes))
                return false;
            branch.frame = static_cast<int>(frame);
            InputLog check;
            if (!DecodeLog(branch.inputs.data(), branch.inputs.size(), check))
                return false;
            project.branches.push_back(std::move(branch));
        }
        else if (memcmp(tag, "STAT", 4) == 0)
        {
            State state;
            uint16_t length = 0;
            uint32_t bytes = 0;
            if (!get(&length, 2))
                return false;
            state.name.resize(length);
            if (!get(&state.name[0], length * sizeof(wchar_t)) || !get(&bytes, 4) || !bytesUntilEnd(state.data, bytes))
                return false;
            if (version >= 2)
            {
                uint32_t frame = 0, inputs = 0;
                if (!get(&frame, 4) || !get(&inputs, 4) || !bytesUntilEnd(state.inputs, inputs))
                    return false;
                state.frame = static_cast<int>(frame);
            }
            else
            {
                state.frame = StateFileFrame(state.data);
            }
            InputLog check;
            if (!state.inputs.empty() && !DecodeLog(state.inputs.data(), state.inputs.size(), check))
                return false;
            project.states.push_back(std::move(state));
        }
        else if (memcmp(tag, "SELS", 4) == 0)
        {
            uint32_t selected = 0;
            if (!get(&selected, 4))
                return false;
            project.selectedState = static_cast<int>(selected);
        }
        else if (memcmp(tag, "SELB", 4) == 0)
        {
            uint32_t selected = 0;
            if (!get(&selected, 4))
                return false;
            project.selectedBranch = static_cast<int>(selected);
        }
        else if (memcmp(tag, "FLOW", 4) == 0)
        {
            uint32_t flow = 0;
            if (!get(&flow, 4))
                return false;
            project.workflow = flow == 0 ? Workflow::Classic : Workflow::PianoRoll;
        }
        else if (memcmp(tag, "MODE", 4) == 0)
        {
            uint32_t mode = 0;
            if (!get(&mode, 4))
                return false;
            project.readOnly = mode == 1;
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
    if (project.selectedState < -1 || project.selectedState >= static_cast<int>(project.states.size()))
        project.selectedState = static_cast<int>(project.states.size()) - 1;
    if (project.selectedBranch < -1 || project.selectedBranch >= static_cast<int>(project.branches.size()))
        project.selectedBranch = static_cast<int>(project.branches.size()) - 1;
    *error = nullptr;
    return true;
}

// Switches to another project (already read), saving the current one first.
// The current match only follows the new movie if it's empty (recording
// starts here).
void SwitchTo(const std::wstring& path, Contents contents)
{
    SaveNow();
    {
        Lock lock;
        g_path = path;
        g_project = std::move(contents);
        g_dirty = false;
        g_pendingLoad = PendingLoad{};
        g_branchArmed = g_branchActive = false;
        ++g_statesVersion;
        g_onMovie = g_project.movie.empty();
        if (g_onMovie)
            g_project.movie = g_timeline;  // the match so far starts the movie
        ++g_movieVersion;
        g_dirty = g_onMovie && !g_project.movie.empty();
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
// Files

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
    bool classic = contents.workflow == Workflow::Classic;
    size_t items = classic ? contents.states.size() : contents.branches.size(), frames = contents.movie.size();
    SwitchTo(path, std::move(contents));
    SetMessage("Opened %s (%s, %zu %s%s, %zu frames)", Narrow(FileName(path, true)).c_str(),
               classic ? "classic" : "piano roll", items, classic ? "state" : "branch",
               items == 1 ? "" : (classic ? "s" : "es"), frames);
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
    bool classic = g_project.workflow == Workflow::Classic;
    size_t items = classic ? g_project.states.size() : g_project.branches.size();
    snprintf(out, size, "%s: %zu %s%s, %zu frames%s", Narrow(FileName(g_path, false)).c_str(), items,
             classic ? "state" : "branch", items == 1 ? "" : (classic ? "s" : "es"), g_project.movie.size(),
             g_dirty ? " (saving...)" : "");
}

void Message(char* out, size_t size)
{
    Lock lock;
    strcpy_s(out, size, g_message);
}

// ----------------------------------------------------------------------------
// Workflow

Workflow GetWorkflow()
{
    Lock lock;
    return g_project.workflow;
}

void SetWorkflow(Workflow workflow)
{
    if (workflow == Workflow::PianoRoll)
    {
        const char* error = nullptr;
        SwitchToPianoRoll(-1, &error);
        return;
    }
    {
        Lock lock;
        if (g_project.workflow == workflow)
            return;
        g_project.workflow = workflow;
        g_pendingLoad = PendingLoad{};
        g_branchArmed = g_branchActive = false;
        g_dirty = true;
    }
    SetMessage("Workflow: classic");
}

bool SwitchToPianoRoll(int state, const char** error)
{
    char message[200];
    {
        Lock lock;
        if (g_project.workflow == Workflow::PianoRoll)
        {
            *error = "the project already uses the piano roll";
            return false;
        }
        InputLog& movie = g_project.movie;
        int kept = -1;
        if (state >= 0)
        {
            if (state >= static_cast<int>(g_project.states.size()))
            {
                *error = "no such save state";
                SetMessage("Can't switch to the piano roll: %s", *error);
                return false;
            }
            const State& from = g_project.states[state];
            InputLog chosen;
            if (from.inputs.empty() || !DecodeLog(from.inputs.data(), from.inputs.size(), chosen))
            {
                *error = "that save state has no inputs of its own";
                SetMessage("Can't switch to the piano roll: %s", *error);
                return false;
            }
            std::vector<uint8_t> current = EncodeLog(movie, movie.size());
            if (current != from.inputs)
            {
                // Movie work no branch holds: kept as a piano roll branch,
                // with the latest classic state on it as its save state.
                if (!movie.empty() && !MovieInBranchLocked())
                {
                    const State* latest = nullptr;
                    for (const State& other : g_project.states)
                        if (!other.inputs.empty() && other.frame >= 0 &&
                            static_cast<size_t>(other.frame) < movie.size() &&
                            EncodedPrefix(other.inputs, current) && (!latest || other.frame > latest->frame))
                            latest = &other;
                    if (latest)
                    {
                        Branch backup;
                        backup.name = NowName(latest->frame);
                        backup.frame = latest->frame;
                        backup.state = latest->data;
                        backup.inputs = std::move(current);
                        g_project.branches.push_back(std::move(backup));
                        kept = static_cast<int>(g_project.branches.size());
                    }
                }
                DropAnchorsFromLocked(FirstDifference(movie, chosen));
                movie = std::move(chosen);
                g_onMovie = false;  // the match played something else
                MovieChangedLocked();
            }
        }
        // Classic states on the movie become the piano roll's save states.
        std::vector<uint8_t> encoded = EncodeLog(movie, movie.size());
        int seeded = 0;
        for (const State& other : g_project.states)
            if (!other.inputs.empty() && other.frame >= 0 && static_cast<size_t>(other.frame) < movie.size() &&
                !g_project.anchors.count(other.frame) && EncodedPrefix(other.inputs, encoded))
            {
                g_project.anchors[other.frame] = other.data;
                ++seeded;
            }
        g_project.workflow = Workflow::PianoRoll;
        g_pendingLoad = PendingLoad{};
        g_branchArmed = g_branchActive = false;
        g_dirty = true;
        int n = snprintf(message, sizeof(message), "Piano roll: ");
        if (state >= 0)
            n += snprintf(message + n, sizeof(message) - n, "the movie is the branch to state %d (%zu frames)",
                          state + 1, movie.size());
        else
            n += snprintf(message + n, sizeof(message) - n, "kept the movie (%zu frames)", movie.size());
        n += snprintf(message + n, sizeof(message) - n, ", %d save state%s from it", seeded, seeded == 1 ? "" : "s");
        if (kept > 0)
            snprintf(message + n, sizeof(message) - n, "; the old movie is branch %d", kept);
    }
    SetMessage("%s", message);
    return true;
}

// ----------------------------------------------------------------------------
// Classic: save states

int StateCount()
{
    Lock lock;
    return static_cast<int>(g_project.states.size());
}

int SelectedState()
{
    Lock lock;
    return g_project.selectedState;
}

void SelectState(int index)
{
    Lock lock;
    if (index >= 0 && index < static_cast<int>(g_project.states.size()) && index != g_project.selectedState)
    {
        g_project.selectedState = index;
        g_dirty = true;
    }
}

void SelectStateRelative(int delta)
{
    Lock lock;
    int count = static_cast<int>(g_project.states.size());
    if (count > 0)
    {
        int selected = g_project.selectedState < 0 ? 0 : g_project.selectedState;
        g_project.selectedState = (selected + delta % count + count) % count;
        g_dirty = true;
    }
}

bool StateLabel(int index, char* out, size_t size)
{
    Lock lock;
    int count = static_cast<int>(g_project.states.size());
    if (index < 0 || index >= count)
        return false;
    // "20261111-213045_f1520" -> "3/7  11/11 21:30:45  frame 1520"
    std::string name = Narrow(g_project.states[index].name);
    int y, mo, d, h, mi, sec, frame = -1;
    if (sscanf_s(name.c_str(), "%4d%2d%2d-%2d%2d%2d_f%d", &y, &mo, &d, &h, &mi, &sec, &frame) >= 6)
        snprintf(out, size, "%d/%d  %02d/%02d %02d:%02d:%02d  frame %d", index + 1, count, mo, d, h, mi, sec,
                 g_project.states[index].frame);
    else
        snprintf(out, size, "%d/%d  %s", index + 1, count, name.c_str());
    return true;
}

int StateFrame(int index)
{
    Lock lock;
    return index >= 0 && index < static_cast<int>(g_project.states.size()) ? g_project.states[index].frame : -1;
}

bool HasState(const std::wstring& name)
{
    Lock lock;
    for (const State& state : g_project.states)
        if (state.name == name)
            return true;
    return false;
}

std::vector<TreeNode> StateTree()
{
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
                if (EncodedPrefix(states[a].inputs, states[b].inputs))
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
                           EncodedPrefix(state.inputs, movie);
        }
    }
    return tree;
}

void SaveState(const std::wstring& name, std::vector<uint8_t> state, int matchFrame)
{
    {
        Lock lock;
        State saved;
        saved.name = name;
        saved.data = std::move(state);
        saved.frame = matchFrame;
        if (matchFrame >= 0)
            saved.inputs = EncodeLog(Prefix(g_timeline, matchFrame), static_cast<size_t>(matchFrame) + 1);
        g_project.states.push_back(std::move(saved));
        g_project.selectedState = static_cast<int>(g_project.states.size()) - 1;
        g_dirty = true;
        ++g_statesVersion;
    }
    SetEvent(g_saveNow);  // save states are written right away
}

bool PrepareStateLoad(int index, std::vector<uint8_t>& data, std::wstring& name, const char** error)
{
    Lock lock;
    g_pendingLoad = PendingLoad{};
    // A branch's start state plays that branch; any other load, the movie.
    bool branch = g_branchArmed;
    g_branchArmed = false;
    g_branchActive = false;
    if (index < 0)
        index = g_project.selectedState;
    if (index < 0 || index >= static_cast<int>(g_project.states.size()))
    {
        *error = "no save state selected";
        return false;
    }
    const State& state = g_project.states[index];
    PendingLoad pending;
    pending.kind = PendingLoad::Kind::State;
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
    data = state.data;
    name = state.name;
    g_branchActive = branch;
    g_pendingLoad = std::move(pending);
    return true;
}

bool PrepareBranchPlay(int target, int* start, const char** error)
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
        *error = "that state has no inputs of its own";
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
    int selected = g_project.selectedState;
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

// ----------------------------------------------------------------------------
// Piano roll: branches

std::vector<BranchInfo> Branches()
{
    Lock lock;
    std::vector<BranchInfo> out;
    for (const Branch& branch : g_project.branches)
        out.push_back({ branch.name, branch.frame, EncodedFrames(branch.inputs) });
    return out;
}

int BranchCount()
{
    Lock lock;
    return static_cast<int>(g_project.branches.size());
}

int SelectedBranch()
{
    Lock lock;
    return g_project.selectedBranch;
}

void SelectBranch(int index)
{
    Lock lock;
    if (index >= 0 && index < static_cast<int>(g_project.branches.size()) && index != g_project.selectedBranch)
    {
        g_project.selectedBranch = index;
        g_dirty = true;
    }
}

void SelectBranchRelative(int delta)
{
    Lock lock;
    int count = static_cast<int>(g_project.branches.size());
    if (count > 0)
    {
        int selected = g_project.selectedBranch < 0 ? 0 : g_project.selectedBranch;
        g_project.selectedBranch = (selected + delta % count + count) % count;
        g_dirty = true;
    }
}

bool BranchLabel(int index, char* out, size_t size)
{
    Lock lock;
    int count = static_cast<int>(g_project.branches.size());
    if (index < 0 || index >= count)
        return false;
    const Branch& branch = g_project.branches[index];
    int y, mo, d, h, mi, s, frame;
    if (swscanf_s(branch.name.c_str(), L"%4d%2d%2d-%2d%2d%2d_f%d", &y, &mo, &d, &h, &mi, &s, &frame) == 7)
        snprintf(out, size, "%d/%d  %02d/%02d %02d:%02d:%02d  frame %d", index + 1, count, mo, d, h, mi, s,
                 branch.frame);
    else
        snprintf(out, size, "%d/%d  %s  frame %d", index + 1, count, Narrow(branch.name).c_str(), branch.frame);
    return true;
}

bool HasBranch(const std::wstring& name)
{
    Lock lock;
    for (const Branch& branch : g_project.branches)
        if (branch.name == name)
            return true;
    return false;
}

void SaveBranch(const std::wstring& name, std::vector<uint8_t> state, int matchFrame)
{
    {
        Lock lock;
        Branch branch;
        branch.name = name;
        branch.frame = matchFrame;
        branch.state = state;
        // Following the movie: all of it, frames ahead included. Otherwise
        // what the match played.
        if (g_onMovie)
        {
            branch.inputs = EncodeLog(g_project.movie, g_project.movie.size());
            if (matchFrame >= 0)
                g_project.anchors[matchFrame] = std::move(state);
        }
        else
        {
            int frame = std::max(matchFrame, 0);
            branch.inputs = EncodeLog(Prefix(g_timeline, frame), static_cast<size_t>(frame) + 1);
        }
        g_project.branches.push_back(std::move(branch));
        g_project.selectedBranch = static_cast<int>(g_project.branches.size()) - 1;
        g_dirty = true;
    }
    SetEvent(g_saveNow);  // branches are written right away
}

bool DeleteBranch(int index)
{
    {
        Lock lock;
        if (index < 0 || index >= static_cast<int>(g_project.branches.size()))
            return false;
        g_project.branches.erase(g_project.branches.begin() + index);
        int count = static_cast<int>(g_project.branches.size());
        if (g_project.selectedBranch >= count || g_project.selectedBranch > index)
            --g_project.selectedBranch;
        if (g_project.selectedBranch < 0 && count > 0)
            g_project.selectedBranch = 0;
        g_dirty = true;
    }
    SetEvent(g_saveNow);
    return true;
}

// ----------------------------------------------------------------------------
// Anchors

bool WantsAnchor(int matchFrame)
{
    Lock lock;
    if (g_project.workflow != Workflow::PianoRoll || !g_onMovie || matchFrame < 0 ||
        matchFrame >= static_cast<int>(g_project.movie.size()))
        return false;
    auto& anchors = g_project.anchors;
    auto after = anchors.upper_bound(matchFrame);
    return after == anchors.begin() || matchFrame - std::prev(after)->first >= kAnchorInterval;
}

void AddAnchor(int matchFrame, std::vector<uint8_t> state)
{
    Lock lock;
    if (!g_onMovie || matchFrame < 0 || matchFrame >= static_cast<int>(g_project.movie.size()))
        return;
    g_project.anchors[matchFrame] = std::move(state);
    g_dirty = true;
}

int SeekStart(int frame)
{
    Lock lock;
    auto after = g_project.anchors.upper_bound(frame);
    return after == g_project.anchors.begin() ? -1 : std::prev(after)->first;
}

std::vector<int> AnchorFrames(int first, int last)
{
    Lock lock;
    std::vector<int> out;
    for (auto it = g_project.anchors.lower_bound(first); it != g_project.anchors.end() && it->first <= last; ++it)
        out.push_back(it->first);
    return out;
}

int AnchorCount()
{
    Lock lock;
    return static_cast<int>(g_project.anchors.size());
}

// ----------------------------------------------------------------------------
// Loading

bool PrepareBranchLoad(int index, std::vector<uint8_t>& state, std::wstring& name, const char** error)
{
    Lock lock;
    g_pendingLoad = PendingLoad{};
    if (index < 0)
        index = g_project.selectedBranch;
    if (index < 0 || index >= static_cast<int>(g_project.branches.size()))
    {
        *error = "no branch selected";
        return false;
    }
    const Branch& branch = g_project.branches[index];
    state = branch.state;
    name = branch.name;
    g_pendingLoad.kind = PendingLoad::Kind::Branch;
    g_pendingLoad.frame = branch.frame;
    g_pendingLoad.branch = index;
    return true;
}

bool PrepareAnchorLoad(int frame, std::vector<uint8_t>& state, const char** error)
{
    Lock lock;
    g_pendingLoad = PendingLoad{};
    auto it = g_project.anchors.find(frame);
    if (it == g_project.anchors.end())
    {
        *error = "that frame's automatic save state is gone (the movie changed)";
        return false;
    }
    state = it->second;
    g_pendingLoad.kind = PendingLoad::Kind::Anchor;
    g_pendingLoad.frame = frame;
    return true;
}

void OnStateLoaded(int matchFrame)
{
    char message[200] = "";
    {
        Lock lock;
        PendingLoad pending = g_pendingLoad;
        g_pendingLoad = PendingLoad{};
        if (matchFrame < 0)
            return;
        if (pending.kind == PendingLoad::Kind::Branch && pending.branch >= 0 &&
            pending.branch < static_cast<int>(g_project.branches.size()))
        {
            // Work that isn't in any branch is kept as one first (with the
            // latest anchor as its save state).
            int kept = -1;
            if (!MovieInBranchLocked() && !g_project.anchors.empty())
            {
                const auto& [frame, state] = *g_project.anchors.rbegin();
                Branch backup;
                backup.name = NowName(frame);
                backup.frame = frame;
                backup.state = state;
                backup.inputs = EncodeLog(g_project.movie, g_project.movie.size());
                g_project.branches.push_back(std::move(backup));
                kept = static_cast<int>(g_project.branches.size());
            }
            const Branch& branch = g_project.branches[pending.branch];
            InputLog inputs;
            DecodeLog(branch.inputs.data(), branch.inputs.size(), inputs);  // checked when read or made
            DropAnchorsFromLocked(FirstDifference(g_project.movie, inputs));
            g_project.movie = std::move(inputs);
            g_project.anchors[branch.frame] = branch.state;
            g_project.selectedBranch = pending.branch;
            MovieChangedLocked();
            if (kept > 0)
                snprintf(message, sizeof(message), "Loaded branch %d (the movie before it is kept as branch %d)",
                         pending.branch + 1, kept);
            else
                snprintf(message, sizeof(message), "Loaded branch %d: it's now the movie", pending.branch + 1);
        }
        if (pending.kind == PendingLoad::Kind::State)
        {
            // Classic: the match's history is now the state's (its own
            // inputs, or for a state without any, the movie's). Read+write:
            // they become the movie, and it carries on from here. Read-only:
            // PrepareStateLoad checked it's on the movie.
            g_timeline = Prefix(pending.hasInputs ? pending.inputs : g_project.movie, matchFrame);
            bool readOnly = g_project.readOnly;
            JoinMovieLocked();
            if (!readOnly)
                snprintf(message, sizeof(message), "Recording the movie from frame %d", matchFrame);
        }
        else
        {
            g_timeline = Prefix(g_project.movie, matchFrame);
            // Anything the tool didn't prepare (the game's own load in
            // training mode) leaves the match off the movie.
            g_onMovie = pending.kind != PendingLoad::Kind::None;
        }
    }
    if (message[0])
        SetMessage("%s", message);
}

void OnNewMatch()
{
    bool waiting, classic;
    {
        Lock lock;
        g_timeline.clear();
        g_pendingLoad = PendingLoad{};
        g_branchArmed = g_branchActive = false;
        waiting = !g_project.movie.empty();
        classic = g_project.workflow == Workflow::Classic;
        g_onMovie = !waiting;  // an empty movie records from the start
        if (!waiting)
            g_project.anchors.clear();
    }
    if (waiting)
        SetMessage(classic ? "New match: the movie is left alone until you load one of this project's states"
                           : "New match: go to a frame or load a branch to carry on with the movie");
}

// ----------------------------------------------------------------------------
// Mode and the movie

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
    if (g_project.workflow == Workflow::Classic)
    {
        // Read+write on the movie (or the branch being played): the movie
        // continues from the frame the match is at (its later frames are
        // dropped).
        if (!readOnly && g_onMovie)
            JoinMovieLocked();
        g_branchArmed = g_branchActive = false;
        return;
    }
    // Piano roll: read+write after playing past the movie's end: what was
    // played there joins the movie, and recording carries on from here.
    InputLog& movie = g_project.movie;
    if (!readOnly && g_onMovie && g_timeline.size() > movie.size())
    {
        movie.insert(movie.end(), g_timeline.begin() + movie.size(), g_timeline.end());
        MovieChangedLocked();
    }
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

uint64_t MovieVersion()
{
    Lock lock;
    return g_movieVersion;
}

bool OnMovie()
{
    Lock lock;
    return g_onMovie;
}

int TimelineFrame()
{
    Lock lock;
    return static_cast<int>(g_timeline.size()) - 1;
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
    // Extending the movie with neutral frames: if the match played past its
    // end, it played something else there.
    if (frame >= static_cast<int>(movie.size()) && g_onMovie && g_timeline.size() > movie.size())
        g_onMovie = false;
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
    DropAnchorsFromLocked(frame);
    MovieChangedLocked();
    // The match already played this frame with what was there before.
    if (g_onMovie && frame < static_cast<int>(g_timeline.size()) &&
        !Same(g_timeline[frame].players[player], input))
        g_onMovie = false;
    return true;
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
    if (!g_onMovie)
        return;
    InputLog& movie = g_project.movie;
    if (g_project.readOnly)
    {
        // Played differently from what's being played back: no longer
        // following it. (Past its end the movie is still the start of what's
        // played, so switching to read+write there carries on recording.)
        const InputLog& source = g_branchActive ? g_branch : movie;
        if (frame < source.size() && !Same(source[frame].players[player], input))
            g_onMovie = g_branchActive = false;
        return;
    }
    // Recording: classic drops the frames after this one (a new timeline);
    // the piano roll overwrites this frame and keeps them.
    bool changed = g_project.workflow == Workflow::Classic ? PutTruncate(movie, frame, player, input)
                                                           : Put(movie, frame, player, input);
    if (changed)
    {
        DropAnchorsFromLocked(matchFrame);
        MovieChangedLocked();
    }
}

}  // namespace project
