// TAS projects (.r2m files). A project holds one TAS: one movie (every
// player's input on every match frame) and the read-only / read+write mode,
// worked on in one of two workflows that never see each other's save
// states:
//
// Classic (re-recording, as in Dolphin or FCEUX):
//   - Save states (Num7) each keep a copy of the inputs that led to them, so
//     they form a tree of branches on their own (the Branches panel).
//   - Read+write: loading a state makes its inputs the movie, and recording
//     carries on from its frame (the movie's later frames are dropped).
//   - Read-only: loading a state plays the movie on from it; a state that
//     isn't on the movie's timeline is refused. Playing a branch plays one
//     state's own inputs instead of the movie.
//
// Piano roll (as in BizHawk's TAStudio):
//   - The piano roll shows and edits the movie. Recording (read+write)
//     overwrites the frame the match is on and keeps the frames after it.
//   - Automatic save states ("anchors") every few frames while the match
//     follows the movie, so going to any frame only replays a few. Changing
//     frame F drops the anchors from F on.
//   - Branches are saved on purpose (Num7): the whole movie plus a save state
//     at that frame. Loading one makes it the movie; movie work that isn't in
//     any branch is kept as one first.
//
// The match "follows the movie" from loading one of the workflow's states
// (or from the start of a match with an empty movie) until it plays a frame
// differently. Both workflows edit the same movie, so a project can switch;
// each one's states simply stop matching where the other changed the movie.
//
// One project is always open: at startup the last one used, else
// Documents\Rivals 2 TAS\Untitled.r2m. Changes are saved automatically.
// Opening a project also writes <file>.bak, a copy as it was when opened.
//
// File layout: "R2MPROJ1", uint32 version (3), then chunks (4-byte tag, uint32
// size, payload); unknown chunks are skipped.
//   INPT  the movie (an input log)
//   MODE  uint32 1 = read-only
//   FLOW  uint32 workflow: 0 classic, 1 piano roll
//   STAT  a classic save state: uint16 name length, UTF-16 name, uint32 size,
//         the .r2state bytes, uint32 match frame, uint32 size, its inputs
//   SELS  uint32 selected classic save state
//   ANCH  a piano roll anchor: uint32 match frame, then the .r2state bytes
//         (about one a second is kept in the file; the rest live in memory)
//   BRCH  a piano roll branch: uint16 name length, UTF-16 name, uint32 frame,
//         uint32 size, the .r2state bytes, uint32 size, its input log
//   SELB  uint32 selected piano roll branch
// An input log is uint32 frame count, uint8 player count, then per frame a
// uint8 mask of players whose input changed from the frame before, and for
// each, uint16 bit count and the input bytes. Versions 1 and 2 were classic
// only (version 1 states had no inputs of their own: each gets the movie up
// to its frame); they open as classic projects.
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

std::wstring Path();
std::wstring Folder();  // the open project's folder, for file dialogs
// "Name: 3 states, 4512 frames" (classic) / "Name: 3 branches, ..." (piano
// roll), plus " (saving...)" with unsaved changes.
void Describe(char* out, size_t size);
void Message(char* out, size_t size);

// ---------------------------------------------------------------------------
// Workflow
// ---------------------------------------------------------------------------

enum class Workflow
{
    Classic,
    PianoRoll,
};
Workflow GetWorkflow();
// Switching to the piano roll keeps the movie (as SwitchToPianoRoll(-1)).
void SetWorkflow(Workflow workflow);
// Classic -> piano roll, starting from the branch that leads to classic save
// state `state` (its inputs become the movie), or with the movie as it is
// (-1). Movie work that no branch holds is kept as a piano roll branch first,
// and the classic states on the resulting movie also become the piano roll's
// automatic save states, so going to a frame works right away. The classic
// states themselves stay as they are.
bool SwitchToPianoRoll(int state, const char** error);

// ---------------------------------------------------------------------------
// Classic: save states and their tree
// ---------------------------------------------------------------------------

int StateCount();
int SelectedState();
void SelectState(int index);
void SelectStateRelative(int delta);
// "3/7  11/11 21:30:45  frame 1520"
bool StateLabel(int index, char* out, size_t size);
int StateFrame(int index);  // -1 if there's no such state
bool HasState(const std::wstring& name);
// The states as a tree of branches. A state's parent is the latest-frame
// state whose input history is the start of its own (so it was played from
// there). The first state of each match is a root. `onMovie`: the movie
// passes through it.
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
void SaveState(const std::wstring& name, std::vector<uint8_t> state, int matchFrame);
// Before loading state `index` (-1: the selected one): its bytes, and (in
// read-only) a check that it's on the movie's timeline (or the branch being
// played).
bool PrepareStateLoad(int index, std::vector<uint8_t>& state, std::wstring& name, const char** error);
// Playing one branch: the inputs saved in state `target`, from an earlier
// state on its branch (`start`: the selected state if it's on the way, else
// the branch's first state). The movie is left alone. Call in read-only, then
// load `start`; until another load, mode switch, match or project, read-only
// plays these inputs instead of the movie.
bool PrepareBranchPlay(int target, int* start, const char** error);
bool PlayingBranch();

// ---------------------------------------------------------------------------
// Piano roll: branches
// ---------------------------------------------------------------------------

struct BranchInfo
{
    std::wstring name;
    int frame;   // where its save state is
    int length;  // its movie's frames
};
std::vector<BranchInfo> Branches();
int BranchCount();
int SelectedBranch();  // -1: none
void SelectBranch(int index);
void SelectBranchRelative(int delta);
// "3/7  12/13 15:42:07  frame 1520"
bool BranchLabel(int index, char* out, size_t size);
bool HasBranch(const std::wstring& name);
// A new branch from a save state the game made at `matchFrame`: the movie
// (if the match follows it; else what the match played) plus that state.
// Selects it. The state also becomes an anchor.
void SaveBranch(const std::wstring& name, std::vector<uint8_t> state, int matchFrame);
bool DeleteBranch(int index);

// ---------------------------------------------------------------------------
// Piano roll: anchors (automatic save states)
// ---------------------------------------------------------------------------

// Frames between anchors.
constexpr int kAnchorInterval = 10;
// True in the piano roll workflow if the match follows the movie and has no
// anchor in the last kAnchorInterval frames: time to save one (game thread).
bool WantsAnchor(int matchFrame);
// Keeps a save state the game made at `matchFrame` as an anchor, if the
// match still follows the movie.
void AddAnchor(int matchFrame, std::vector<uint8_t> state);
// The latest anchor at or before `frame`, or -1.
int SeekStart(int frame);
// The anchors' frames in [first, last], for the piano roll.
std::vector<int> AnchorFrames(int first, int last);
int AnchorCount();

// ---------------------------------------------------------------------------
// Loading (game thread). Prepare* hand out the state's .r2state bytes and
// remember what's being loaded; OnStateLoaded runs when the game's LoadState
// does and applies it (a classic state's inputs or a piano roll branch
// becomes the movie).
// ---------------------------------------------------------------------------

bool PrepareBranchLoad(int index, std::vector<uint8_t>& state, std::wstring& name, const char** error);
bool PrepareAnchorLoad(int frame, std::vector<uint8_t>& state, const char** error);
void OnStateLoaded(int matchFrame);
void OnNewMatch();

// ---------------------------------------------------------------------------
// Mode and the movie
// ---------------------------------------------------------------------------

bool ReadOnly();
void SetReadOnly(bool readOnly);

int MovieFrames();
bool MovieInput(int matchFrame, int player, uint8_t* out, size_t size, uint64_t* bits);
// What read-only plays: the classic branch being played, else the movie.
int PlaybackFrames();
bool PlaybackInput(int matchFrame, int player, uint8_t* out, size_t size, uint64_t* bits);
// Bumped whenever the movie changes.
uint64_t MovieVersion();
// True while the match follows the movie (see the top).
bool OnMovie();
// The last frame the current match has played, or -1.
int TimelineFrame();

// Piano roll editing.
// One player's input on a movie frame, to edit: the movie's, or past its
// end a neutral input (no buttons, sticks at rest) shaped like that player's
// input on the last frame. False if there's nothing to go on.
bool EditableInput(int frame, int player, uint8_t* out, size_t size, uint64_t* bits);
// Writes one player's input on one frame; the frames after it stay. A frame
// past the end extends the movie with neutral frames. Drops the anchors from
// that frame on, and if the match already played it differently, the match
// no longer follows the movie.
bool EditMovie(int frame, int player, const uint8_t* bytes, uint64_t bits);

// From the server's input reads (game thread): what the match ran on. In
// read+write while following the movie, it's recorded into the movie
// (classic: dropping the frames after it; piano roll: keeping them).
void RecordInput(int matchFrame, int player, const uint8_t* bytes, uint64_t bits);

}  // namespace project
