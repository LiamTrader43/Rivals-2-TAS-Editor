// Movie playback and going to frames (project.h has the model).
//
// In read-only, while the match follows the movie, every player's input on
// each frame is replaced by the movie's (or, classic, the branch being
// played). Past its end the live input (controller or overlay) takes over. In
// read+write the live input is recorded into the movie instead.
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
bool Active();  // replacing inputs with the movie's now
// Classic: plays the branch that leads to state `target` (its saved inputs)
// from an earlier state on it: switches to read-only and loads that state.
// The movie is left alone. See project::PrepareBranchPlay.
void PlayBranch(int target);
// For the overlay: the mode and what it's doing, e.g. "Read-only: playing
// frame 1520 / 4000".
void Describe(char* out, size_t size);

// Piano roll (overlay thread). Before editing the movie: read-only, since
// recording would overwrite the edits as the match reaches them.
void BeforeEdit();
// Piano roll: goes to `frame`: pauses, loads the latest automatic save state
// at or before it (read-only) and steps the movie forward to `frame`.
void SeekTo(int frame);
// The frame a seek is heading to, or -1.
int SeekTarget();

// Game thread. Rewrites one player's input with the movie's for that match
// frame; returns true if it did.
bool Apply(int matchFrame, int player, uint8_t* bytes, uint64_t bits);

// From states.cpp, after project::OnStateLoaded: a state loaded (LoadState).
void OnStateLoaded(int matchFrame);
// A new match.
void OnNewMatch();

}  // namespace playback
