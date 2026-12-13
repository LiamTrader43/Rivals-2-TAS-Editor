// Movie playback. See playback.h.

#include "playback.h"

#include <windows.h>

#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstring>

#include "project.h"
#include "shared.h"
#include "states.h"

namespace playback
{
namespace
{

std::atomic<bool> g_active{ false };
std::atomic<int> g_end{ -1 };    // the movie's last frame
std::atomic<int> g_frame{ -1 };  // the last frame the server played back
std::atomic<int> g_branchTarget{ -1 };  // playing the branch to this state, or -1 (the movie)
std::atomic<int> g_seekTarget{ -1 };    // SeekTo: step to this frame once the state loads
std::atomic<ULONGLONG> g_seekAt{ 0 };
constexpr ULONGLONG kSeekTimeoutMs = 10000;  // a load that never happened doesn't step later

SRWLOCK g_noteLock = SRWLOCK_INIT;
char g_note[160] = "";  // shown in read-only while not playing

void SetNote(const char* format, ...)
{
    char text[sizeof(g_note)];
    va_list args;
    va_start(args, format);
    vsnprintf(text, sizeof(text), format, args);
    va_end(args);
    AcquireSRWLockExclusive(&g_noteLock);
    strcpy_s(g_note, text);
    ReleaseSRWLockExclusive(&g_noteLock);
    TasLog("playback: %s", text);
}

}  // namespace

void SetReadOnly(bool readOnly)
{
    bool wasActive = g_active.exchange(false);
    if (!readOnly && wasActive)
        TasLog("playback: read+write at frame %d; recording the movie from there", g_frame.load());
    if (readOnly)
        SetNote("Read-only: load a state to play the movie from it");
    project::SetReadOnly(readOnly);
}

void PlayBranch(int target)
{
    SetReadOnly(true);
    int start = -1;
    const char* error = nullptr;
    if (!project::PrepareBranch(target, &start, &error))
    {
        SetNote("Can't play the branch to state %d: %s", target + 1, error);
        return;
    }
    g_branchTarget = target;
    SetNote("Loading state %d to play the branch to state %d...", start + 1, target + 1);
    project::Select(start);
    states::RequestLoad(start);
}

void BeforeEdit()
{
    if (!project::ReadOnly())
        SetReadOnly(true);
    if (project::PlayingBranch())
    {
        g_active = false;
        SetNote("Read-only: stopped playing the branch to edit the movie");
    }
    if (!g_active && project::OnMovie())
    {
        int frame = project::TimelineFrame();
        int end = project::PlaybackFrames() - 1;
        if (frame >= 0 && end > frame)
        {
            g_end = end;
            g_frame = frame;
            g_active = true;
        }
    }
}

void AfterEdit()
{
    if (g_active && !project::PlayingBranch())
        g_end = project::PlaybackFrames() - 1;
}

void SeekTo(int frame)
{
    const char* why = nullptr;
    if (!TasMatchRunning(&why))
    {
        SetNote("Can't go to frame %d: %s", frame, why);
        return;
    }
    int stateFrame = -1;
    int start = project::SeekStart(frame, &stateFrame);
    if (start < 0)
    {
        SetNote("Can't go to frame %d: no save state on the movie at or before it", frame);
        return;
    }
    SetReadOnly(true);
    TasPause();
    g_seekTarget = frame;
    g_seekAt = GetTickCount64();
    SetNote("Going to frame %d: loading state %d (frame %d)...", frame, start + 1, stateFrame);
    project::Select(start);
    states::RequestLoad(start);
}

int SeekTarget()
{
    return g_seekTarget;
}

void ToggleMode()
{
    SetReadOnly(!project::ReadOnly());
}

bool Active()
{
    return g_active;
}

void Describe(char* out, size_t size)
{
    if (g_active)
    {
        if (project::PlayingBranch())
            snprintf(out, size, "Read-only: playing the branch to state %d: frame %d / %d", g_branchTarget.load() + 1,
                     g_frame.load(), g_end.load());
        else
            snprintf(out, size, "Read-only: playing frame %d / %d", g_frame.load(), g_end.load());
        return;
    }
    if (project::ReadOnly())
    {
        AcquireSRWLockShared(&g_noteLock);
        strcpy_s(out, size, g_note[0] ? g_note : "Read-only: load a state to play the movie from it");
        ReleaseSRWLockShared(&g_noteLock);
        return;
    }
    snprintf(out, size, "%s", project::WritingMovie() ? "Read+write: recording the movie"
                                                      : "Read+write: load one of this project's states to record");
}

bool Apply(int matchFrame, int player, uint8_t* bytes, uint64_t bits, bool authoritative)
{
    if (!g_active || matchFrame < 0)
        return false;
    if (matchFrame > g_end)
    {
        if (authoritative && g_active.exchange(false))
        {
            if (project::PlayingBranch())
                SetNote("Read-only: reached state %d (frame %d); you have control (not recording)",
                        g_branchTarget.load() + 1, g_end.load());
            else
                SetNote("Read-only: the movie ended at frame %d; you have control (not recording)", g_end.load());
        }
        return false;
    }
    uint8_t recorded[32];
    uint64_t recordedBits = 0;
    if (!project::PlaybackInput(matchFrame, player, recorded, sizeof(recorded), &recordedBits) || recordedBits != bits)
        return false;
    memcpy(bytes, recorded, static_cast<size_t>((bits + 7) / 8));
    if (authoritative)
        g_frame = matchFrame;
    return true;
}

void OnStateLoaded(int matchFrame)
{
    // A seek steps on from the loaded state to its frame (paused, so it
    // stops there).
    int seek = g_seekTarget.exchange(-1);
    if (seek >= 0 && GetTickCount64() - g_seekAt < kSeekTimeoutMs && seek > matchFrame)
    {
        TasStep(seek - matchFrame);
        TasLog("playback: going to frame %d: stepping %d frames from %d", seek, seek - matchFrame, matchFrame);
    }
    if (!project::ReadOnly())
    {
        g_active = false;
        return;
    }
    int end = project::PlaybackFrames() - 1;
    if (end <= matchFrame)
    {
        g_active = false;
        SetNote("Read-only: %s ends at frame %d; nothing to play from here",
                project::PlayingBranch() ? "that branch" : "the movie", end);
        return;
    }
    g_end = end;
    g_frame = matchFrame;
    g_active = true;
    TasLog("playback: playing %s from frame %d to %d", project::PlayingBranch() ? "a branch" : "the movie",
           matchFrame + 1, end);
}

void OnNewMatch()
{
    g_active = false;
    g_seekTarget = -1;
    if (project::ReadOnly())
        SetNote("Read-only: load a state to play the movie from it");
}

}  // namespace playback
