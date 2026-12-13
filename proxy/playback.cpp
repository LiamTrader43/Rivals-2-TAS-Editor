// Movie playback and going to frames. See playback.h.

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

std::atomic<int> g_seekTarget{ -1 };  // SeekTo: step to this frame once the state loads
std::atomic<ULONGLONG> g_seekAt{ 0 };
constexpr ULONGLONG kSeekTimeoutMs = 10000;  // a load that never happened doesn't step later

SRWLOCK g_noteLock = SRWLOCK_INIT;
char g_note[160] = "";  // the last thing that happened, shown for a few seconds
ULONGLONG g_noteAt = 0;
constexpr ULONGLONG kNoteMs = 4000;

void SetNote(const char* format, ...)
{
    char text[sizeof(g_note)];
    va_list args;
    va_start(args, format);
    vsnprintf(text, sizeof(text), format, args);
    va_end(args);
    AcquireSRWLockExclusive(&g_noteLock);
    strcpy_s(g_note, text);
    g_noteAt = GetTickCount64();
    ReleaseSRWLockExclusive(&g_noteLock);
    TasLog("playback: %s", text);
}

}  // namespace

void SetReadOnly(bool readOnly)
{
    project::SetReadOnly(readOnly);
}

void ToggleMode()
{
    SetReadOnly(!project::ReadOnly());
}

bool Active()
{
    return project::ReadOnly() && project::OnMovie() && project::TimelineFrame() + 1 < project::PlaybackFrames();
}

void PlayBranch(int target)
{
    SetReadOnly(true);
    int start = -1;
    const char* error = nullptr;
    if (!project::PrepareBranchPlay(target, &start, &error))
    {
        SetNote("Can't play the branch to state %d: %s", target + 1, error);
        return;
    }
    SetNote("Loading state %d to play the branch to state %d...", start + 1, target + 1);
    project::SelectState(start);
    states::RequestLoad(start);
}

void Describe(char* out, size_t size)
{
    // A recent note (going to a frame...) first.
    AcquireSRWLockShared(&g_noteLock);
    bool recent = g_note[0] && GetTickCount64() - g_noteAt < kNoteMs;
    if (recent)
        strcpy_s(out, size, g_note);
    ReleaseSRWLockShared(&g_noteLock);
    if (recent)
        return;

    bool classic = project::GetWorkflow() == project::Workflow::Classic;
    const char* howToStart = classic ? "load one of this project's states" : "go to a frame or load a branch";
    bool branch = project::PlayingBranch();
    int frames = project::PlaybackFrames();
    int frame = project::TimelineFrame();
    bool onMovie = project::OnMovie();
    if (project::ReadOnly())
    {
        if (onMovie && frame + 1 < frames)
            snprintf(out, size, "Read-only: playing %sframe %d / %d", branch ? "the branch: " : "", frame, frames - 1);
        else if (onMovie)
            snprintf(out, size, "Read-only: past the %s's end (frame %d); you have control", branch ? "branch" : "movie",
                     frames - 1);
        else
            snprintf(out, size, "Read-only: %s to play the movie", howToStart);
        return;
    }
    if (onMovie)
        snprintf(out, size, "Read+write: recording frame %d", frame);
    else
        snprintf(out, size, "Read+write: %s to record", howToStart);
}

void BeforeEdit()
{
    if (!project::ReadOnly())
    {
        SetReadOnly(true);
        SetNote("Read-only now, so the match plays your edits");
    }
}

void SeekTo(int frame)
{
    if (project::GetWorkflow() != project::Workflow::PianoRoll)
    {
        SetNote("Going to a frame is part of the piano roll workflow");
        return;
    }
    const char* why = nullptr;
    if (!TasMatchRunning(&why))
    {
        SetNote("Can't go to frame %d: %s", frame, why);
        return;
    }
    int start = project::SeekStart(frame);
    if (start < 0)
    {
        SetNote("Can't go to frame %d: no save state at or before it yet (play the movie there first)", frame);
        return;
    }
    SetReadOnly(true);
    TasPause();
    g_seekTarget = frame;
    g_seekAt = GetTickCount64();
    SetNote("Going to frame %d (from frame %d)...", frame, start);
    states::RequestLoadAnchor(start);
}

int SeekTarget()
{
    return g_seekTarget;
}

bool Apply(int matchFrame, int player, uint8_t* bytes, uint64_t bits)
{
    if (matchFrame < 0 || !project::ReadOnly() || !project::OnMovie())
        return false;
    uint8_t recorded[32];
    uint64_t recordedBits = 0;
    if (!project::PlaybackInput(matchFrame, player, recorded, sizeof(recorded), &recordedBits) ||
        recordedBits != bits)
        return false;
    memcpy(bytes, recorded, static_cast<size_t>((bits + 7) / 8));
    return true;
}

void OnStateLoaded(int matchFrame)
{
    // Going to a frame: step on from the loaded state (paused, so it stops
    // there).
    int seek = g_seekTarget.exchange(-1);
    if (seek < 0 || GetTickCount64() - g_seekAt >= kSeekTimeoutMs)
        return;
    if (seek > matchFrame)
    {
        TasStep(seek - matchFrame);
        TasLog("playback: going to frame %d: stepping %d frames from %d", seek, seek - matchFrame, matchFrame);
    }
    else
        SetNote("At frame %d", seek);
}

void OnNewMatch()
{
    g_seekTarget = -1;
}

}  // namespace playback
