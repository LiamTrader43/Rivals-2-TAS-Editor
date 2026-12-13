// TAS projects (.r2m files). A project holds one TAS: its movie (the input
// log), its save states, and the read-only / read+write mode. Only the open
// project's states are listed, so each TAS keeps its own.
//
// This follows the standard re-recording model (Dolphin, BizHawk, FCEUX;
// see docs/NOTES.md, "TAS projects"):
//   - The movie is every player's input on every match frame.
//   - Each save state keeps a copy of the inputs that led to it: the match's
//     whole input history up to the state's frame.
//   - Read+write: loading a state makes its inputs the movie, and recording
//     carries on from its frame (the movie's later frames are dropped).
//   - Read-only: loading a state plays the movie back from its frame and
//     changes nothing. A state that isn't on the movie's timeline is refused.
//
// Besides the movie, the tool keeps the current match's history (its
// "timeline"): the inputs the game actually ran on, from the match's start or
// the loaded state. Saving a state copies the timeline into it. The movie only
// follows the timeline in read+write while the match is on the movie's
// timeline: after loading one of the project's states, or from the start of a
// match when the movie is empty. A new match on a project that has a movie
// leaves the movie alone until a state is loaded.
//
// One project is always open: at startup the last one used, else
// Documents\Rivals 2 TAS\Untitled.r2m. Changes are saved to the file
// automatically: right away for a save state, every few seconds for the movie,
// and before switching projects. Opening a project also writes <file>.bak, a
// copy as it was when opened.
//
// File layout: "R2MPROJ1", uint32 version (2), then chunks (4-byte tag, uint32
// size, payload); unknown chunks are skipped.
//   STAT  a save state: uint16 name length, UTF-16 name, uint32 size, the
//         .r2state bytes, uint32 match frame, uint32 size, its inputs (an
//         input log, below)
//   SELS  uint32 selected state index
//   MODE  uint32 1 = read-only
//   INPT  the movie (an input log)
// An input log is uint32 frame count, uint8 player count, then per frame a
// uint8 mask of players whose input changed from the frame before, and for
// each, uint16 bit count and the input bytes. Version 1 files had no MODE and
// no inputs in STAT; each state gets the movie up to its frame.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace project
{

// Starts the background thread: opens the last project, then autosaves.
void Start();

// Project files. On failure they return false and say why in Message().
bool New(const std::wstring& path);     // starts an empty project there
bool Open(const std::wstring& path);    // saves the current one first
bool SaveAs(const std::wstring& path);  // copies the project there and switches to it
bool SaveNow();
// Adds .r2state files (e.g. from before projects existed) to the project.
// They have no inputs of their own.
int ImportStates(const std::vector<std::wstring>& files);

std::wstring Path();
std::wstring Folder();  // the open project's folder, for file dialogs
// "Name: 3 states, 4512 frames", plus " (saving...)" when there are unsaved
// changes.
void Describe(char* out, size_t size);
void Message(char* out, size_t size);

// Save states (the bytes of a .r2state file).
int StateCount();
int Selected();
void SelectRelative(int delta);
std::wstring StateName(int index);
bool HasState(const std::wstring& name);
bool StateData(int index, std::vector<uint8_t>& data, std::wstring& name);  // index -1: the selected one
void Select(int index);

// The states as a tree of branches, for the timeline view. A state's parent
// is the latest-frame state whose input history is the start of its own (so
// it was played from there). States without inputs (imported) and the first
// state of each match are roots. `onMovie`: the movie passes through it.
struct TreeNode
{
    int index;   // into the state list
    int parent;  // state index, or -1
    int frame;
    bool onMovie;
};
std::vector<TreeNode> StateTree();

// Stores a state the game saved at `matchFrame`, with the current match's
// inputs up to that frame, as a new state. Selects it.
void SaveState(const std::wstring& name, std::vector<uint8_t> data, int matchFrame);

// Mode.
bool ReadOnly();
void SetReadOnly(bool readOnly);  // read+write while on the movie: the movie continues from here

// The movie.
int MovieFrames();
bool MovieInput(int matchFrame, int player, uint8_t* out, size_t size, uint64_t* bits);

// Piano roll editing.
// Bumped whenever the movie changes (recording, edits, loads, projects).
uint64_t MovieVersion();
// One player's input on a movie frame, to edit: the movie's, or past its
// end a neutral input (no buttons, sticks at rest) shaped like that player's
// input on the last frame. False if there's nothing to go on (an empty movie,
// or a player with no input there).
bool EditableInput(int frame, int player, uint8_t* out, size_t size, uint64_t* bits);
// Writes one player's input on one frame and keeps the frames after it
// (recording drops them; editing doesn't). A frame past the end extends the
// movie with neutral frames. If the current match has already played that
// frame with other inputs, it's no longer on the movie's timeline.
bool EditMovie(int frame, int player, const uint8_t* bytes, uint64_t bits);
// The latest save state on the movie's timeline at or before `frame` (its
// frame in *stateFrame), or -1: where to load from to replay up to `frame`.
int SeekStart(int frame, int* stateFrame);
// The last frame the current match has played (its timeline), or -1.
int TimelineFrame();

// Playing one branch: the inputs saved in state `target`, from an earlier
// state on its branch (`start`: the selected state if it's on the way,
// else the branch's first state). The movie is left alone. Call in
// read-only, then load `start`; until another load, mode switch, match or
// project, read-only plays these inputs instead of the movie.
bool PrepareBranch(int target, int* start, const char** error);
bool PlayingBranch();

// What read-only plays: the branch being played, else the movie.
int PlaybackFrames();
bool PlaybackInput(int matchFrame, int player, uint8_t* out, size_t size, uint64_t* bits);
// True while the movie is being recorded to (read+write, on its timeline).
bool WritingMovie();
// True while the current match is on the movie's timeline.
bool OnMovie();

// Loading a state (game thread). PrepareLoad runs before the game loads it:
// in read-only it refuses a state that isn't on the movie's timeline.
// OnStateLoaded runs when the game's LoadState does.
bool PrepareLoad(int index, const char** error);
void OnStateLoaded(int matchFrame);
void OnNewMatch();

// From the server's input reads (game thread): what the match ran on.
void RecordInput(int matchFrame, int player, const uint8_t* bytes, uint64_t bits);

}  // namespace project
