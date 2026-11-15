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
    if (project::ReadOnly())
        SetNote("Read-only: load a state to play the movie from it");
}

}  // namespace playback
