// TAS overlay: panels over the game window, all shown or hidden with the
// show/hide hotkey (F1 by default):
//   player 1's inputs (both sticks, buttons) to use on the next frames,
//   e.g. before frame advancing
//   player 2's inputs, the same
//   save states & file: the project, its save states, the movie mode
//   branches: the save states as a tree (the timeline)
//   settings: the hotkeys and the layout reset (opened from save states & file)
// Each can be moved (title bar), collapsed (its arrow, or double-click the
// title) and resized (bottom-right corner); where they are is remembered.
#pragma once

#include <cstdint>

namespace overlay
{

// Players with an input panel (match player indices 0 and 1).
constexpr int kPlayers = 2;

// Starts the overlay's window thread (the panels hidden until toggled).
void Start();

// Shows or hides every panel.
void Toggle();
// Shows/hides the piano roll panel (with the overlay).
void TogglePianoRoll();

// True while the panels are shown (that player's panel then also displays
// their real input).
bool InputShown(int player);

// True while the panels are shown: both players' input is then replaced by
// their panel's (hiding the panels gives the controllers back).
bool OverrideActive(int player);

// Rewrites a player's input bits with their panel's inputs. Leaves the
// control-settings bits (96 and up) as the game wrote them.
void ApplyTo(int player, uint8_t* bytes, uint64_t bits);

// A player's real controller input, for their panel's live display.
void SetLive(int player, const uint8_t* bytes, uint64_t bits);

// Shown in each panel's status line.
void SetStatus(bool paused, bool gameFrameAdvance, int serverFrame);

}  // namespace overlay
