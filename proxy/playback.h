// Movie playback, in read-only mode (project.h has the model).
//
// In read-only, loading a state plays the project's movie (or, for Play
// branch, that branch's saved inputs) on from the state's
// frame: every player's input on each following match frame is replaced by
// the movie's, until the movie ends. Then live input (controller or overlay)
// takes over; nothing is recorded to the movie in read-only. Switching to
// read+write during playback takes over at the current frame, and the movie
// continues (is re-recorded) from there.
//
// The movie replaces input in two places, both keyed by frame:
//   - the server simulation's read (snapnet_simulation_get_input): this is
//     what the match actually runs on;
//   - the client's input sampler, so the client's prediction (what's shown)
//     agrees. The sampler fills a SnapNet input record whose frame number is
//     at record+0x40; client and server frames share one numbering.
#pragma once

#include <cstddef>
#include <cstdint>

namespace playback
{

// Any thread (hotkey, overlay, control pipe).
void SetReadOnly(bool readOnly);
void ToggleMode();
// Plays the branch that leads to state `target` (its saved inputs), from
// an earlier state on it: switches to read-only and loads that state. The
// movie is left alone. See project::PrepareBranch.
void PlayBranch(int target);
bool Active();  // replacing inputs now

// Piano roll (overlay thread).
// Before editing the movie: read-only (recording would overwrite the edits),
// no branch playing, and if the match is on the movie, keep playing it from
// the current frame so edits ahead of it take effect as it gets there.
void BeforeEdit();
// After editing: playback runs to the movie's (maybe new) end.
void AfterEdit();
// Goes to `frame`: pauses, loads the latest save state on the movie at or
// before it (read-only) and steps the movie forward to `frame`.
void SeekTo(int frame);
// The frame a seek is heading to, or -1.
int SeekTarget();
// For the overlay: the mode and what it's doing, e.g. "Read-only: playing
// frame 1520 / 4000".
void Describe(char* out, size_t size);

// Game thread. Rewrites one player's input with the movie's for that match
// frame; returns true if it did. `authoritative` is the server's read: a
// frame past the end of the movie there ends playback.
bool Apply(int matchFrame, int player, uint8_t* bytes, uint64_t bits, bool authoritative);

// From states.cpp, after project::OnStateLoaded: a state loaded (LoadState).
void OnStateLoaded(int matchFrame);
// A new match: stop.
void OnNewMatch();

}  // namespace playback
