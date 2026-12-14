// Save states, built on the game's own (training mode) save states.
//
// Saving sends the game's save message for slot 0 and then takes that slot,
// in the .r2state format, into the open TAS project (project.h): when asked
// (Num7) as a classic save state or a piano roll branch, depending on the
// project's workflow, and in the piano roll also as an automatic save state
// ("anchor") every few frames while the match follows the movie. Loading
// writes one back into slot 0 and sends the game's load message.
// States work across game sessions on the same game build.
#pragma once

#include <cstddef>

namespace states
{

// From the snapnet_bitwriter_create hook: detects the game's SaveState and
// remembers its registry and slot. `returnAddressSlot` is the hook's
// _AddressOfReturnAddress().
void OnBitwriterCreated(void** returnAddressSlot);

// From the snapnet_bitreader_create hook: detects the game's LoadState, so
// the match frame jumps back to the loaded state's frame right as it loads.
void OnBitreaderCreated(void** returnAddressSlot);

// The match frame: 0 at the first frame of gameplay, so menus and loading
// don't count. It's the server frame minus an offset that loading resets, so
// loading a state saved at frame 1800 shows 1800 again. -1 outside gameplay.
int MatchFrame(int serverFrame);
bool InGameplay();

// A new SnapNet session (local versus entered): no gameplay yet.
void ResetMatchFrame();
// A game started (the session state became Gameplay) at `serverFrame`: that
// frame is match frame 0. EndGameplay: it ended (results, menus).
void StartGameplay(int serverFrame);
void EndGameplay();

// Once per game frame on the game thread (the client input hook): carries
// out pending save/load requests. `saveStateMessageType` is the
// RivalsSaveStateMessage type index, or -1 before a match.
void OnGameThread(void* client, void* subsystem, int saveStateMessageType, int serverFrame);

// Any thread (hotkeys, overlay, control pipe).
void RequestSave();               // a new classic save state / piano roll branch
void RequestLoad(int index);      // one of them; -1: the selected one
void RequestLoadAnchor(int frame);  // the automatic save state at `frame` (going to a frame)
// The workflow's states (classic) or branches (piano roll), for the panels.
int Count();
int Selected();
void SelectRelative(int delta);
bool Label(int index, char* out, size_t size);
// Last result, for the overlay ("Saved ...", "Load failed: ...").
void LastMessage(char* out, size_t size);

}  // namespace states
