# Research notes

Findings about Rivals of Aether II internals that the TAS tool builds on.
Most of the research was done on the Steam build from early November 2026;
addresses in the text are from that build. The tool now targets the
2026-11-20 patch: see [Updating for a new game patch](#updating-for-a-new-game-patch)
for the current values and how each was found.

## Replay files (`.rpl`): not editable

- Location: `%LOCALAPPDATA%\Rivals2\Saved\Replays\`, named
  `<date>_<time>-<player>(<char>)-<player>(<char>)-Game<n>.rpl`.
- A few minutes of play is 3 to 7 MB (~300 bytes per frame), far more than
  inputs alone would take.
- There's no standard compression (no zstd, lz4 or zip, and the few zlib and
  gzip magic bytes look coincidental). The data is a **bit-packed SnapNet
  stream**: readable `/Game/...` asset paths appear next to the same kind of
  text shifted by a few bits (`K{qzk{`, `{{"k+c{r`). Those are SnapNet
  string pools.
- It mostly records **game state snapshots**, not just inputs, so changing
  inputs in a replay wouldn't change what plays back.

## Netcode: `SnapNetCore.dll`

Rivals 2 uses SnapNet (High Horse Entertainment) for rollback netcode. It
ships as a separate DLL next to the game exe:
`Rivals 2\Rivals2\Binaries\Win64\SnapNetCore.dll` (2.6 MB, 232 named exports,
SHA-256 `453941a66dd919f0e7940bb5dc1546db6a1638e4e9c2432ee7e093825f7a7514`).
SnapNet's API documentation isn't public, so everything here comes from the
binary.

Even local matches run a SnapNet server and client inside the game process
(the editor log showed `Building server baseline`, `Client 7 acknowledged
baseline`).

Export groups that matter for a TAS tool:

| Exports | Relevance |
| --- | --- |
| `snapnet_registry_register_entity`, `_register_scene`, `_register_string_pool` | The game registers every entity type, probably with callbacks that serialize and deserialize its state. Those are the basis for save states. |
| `snapnet_server_rewind_begin` / `_rewind_end` | Temporarily rewinds entities to a past frame (lag compensation). |
| `snapnet_client_replay_play` / `_replay_seek` | Replays can seek to any frame. |
| `snapnet_server_instant_replay_save` / `_start_saved` | Saving and replaying recent history. |
| `snapnet_server_run`, `snapnet_client_run_simulation`, `snapnet_client_run_input` | The per-frame loop: a place for pause and frame advance. |
| `snapnet_simulation_get_input`, `_get_previous_input`, `_get_input_age` | Reading per-frame input from the simulation. |
| `snapnet_client_connect_loopback`, `snapnet_transport_loopback_*` | Local matches. |
| `snapnet_client_connect`, `snapnet_transport_dtls_*` | Online matches (encrypted DTLS). Blocking these blocks online play. |

### Signatures (from decompiling the shipped DLL)

| Export | Signature | Notes |
| --- | --- | --- |
| `snapnet_client_connect` | `void (client*)` | Online connect. Logs "Initiating connection" and starts the transport. |
| `snapnet_client_connect_loopback` | `void (client*, transport*)` | Local-match connect. |
| `snapnet_transport_dtls_create` | `transport* (void)` | Allocates a 0xdfd8-byte DTLS transport. Returning null here would likely crash the game, so this one isn't blocked. |
| `snapnet_transport_loopback_create` | `transport* (size_t buffer_size)` | |
| `snapnet_client_is_loopback` | `bool (client*)` | Asks the client's transport through its interface. |
| `snapnet_registry_create` | `registry* (void)` | 0xf8 bytes. |
| `snapnet_registry_register_entity` | `int32 (registry*, const char* name, uint32 type_hash)` | Only a name and a hash, **no callbacks**. Returns the type index, or -1. |
| `snapnet_server_create` | `server* (config*, ?*)` | Callbacks are probably in the config. Phase 1 dumps it. |
| `snapnet_client_create` | `client* (config*, ?*)` | Same. |
| `snapnet_server_run` | `void (server*, float delta_time)` | Per frame. `float` travels in XMM1, so hooks must declare it. |
| `snapnet_client_run_input` | `void (client*, float delta_time)` | Per frame. |
| `snapnet_client_run_simulation` | `void (client*)` | Per frame. |
| `snapnet_simulation_get_input` | `bitreader* (simulation*, int player)` | That player's input for the frame, rewound to the start; null if empty. |

### Frame timing

Both the server and the client advance from the `delta_time` the game
passes in, not from the wall clock (the wall clock is only used for
networking and hitch detection).

- **Server** (`snapnet_server_run`):
  `accumulator += delta_time × time_scale × tick_rate`, then one tick per
  whole unit, in a loop. Offsets: accumulator `+0x840` (double), tick rate
  `+0x6fc` (int), time scale `+0x8f4` (float), frame counter `+0x8d4` (int).
  A step over 10 ticks is clamped ("Server experienced a large delta
  time!").
- **Client** (`snapnet_client_run_input`): `delta_time` × time scale
  (`+0x994`) × tick rate (`+0x584`) × a speed factor (`+0x7ac`) that keeps
  the client synced ahead of the server. One input frame is sampled per
  whole unit of the accumulator at `+0x6d8`.

So passing `delta_time = 0` pauses both without building up time to catch
up, and network messages keep flowing. Setting the server accumulator to
exactly 1.0 and passing 0 runs exactly one tick. Because of the speed
factor, the client can't be stepped exactly one input frame at a time, so
input is recorded and replayed on the server, through
`snapnet_simulation_get_input`.

The first stepping build only nudged the client by one frame of time per
step, and inputs froze: across 144 steps the server read the same input
every frame. The client input clock at `+0x6d8` is a double whose whole part
is the input frame. Besides the speed factor, the client stops sampling
entirely while the connection counts as interrupted (no server message for
`+0x15c` ms, which a pause causes). So each step now forces samples: time
scale and speed set to 1, the interrupt timeout set to 0, the clock's
fraction set to 0.75, and half a frame of time passed in, which crosses
exactly one whole number. The client is kept at the same lead over the
server that it had when the pause began.

`snapnet_bitreader_get_data(reader)` returns the data pointer (`+0x00`),
and `snapnet_bitreader_get_length(reader)` returns the length in **bits**
(`+0x20`).

## The game's own save states and frame advance (training mode)

Found in `Rivals2-Win64-Shipping.exe` (strings, then `tools/xref.py`, which
follows UE_LOG's static records to the code that uses them):

- **Save states** are a SnapNet reliable message, `URivalsSaveStateMessage`,
  sent client → server. The server handler (`0x14687c530`) reads a
  save/load flag (message `+0x38`), a slot (`+0x74`) and a clear-stats flag
  (`+0x50`), then calls `FRivalsRegistry::SaveState` (`0x14664dcc0`) or
  `LoadState` (`0x14664d1e0`). Its only refusal is "attempting to save/load
  state in online match!" (game state `+0x4e0` set and `+0x480` clear).
  There is **no training-mode check**, so a local versus match should
  accept the message. The game just never sends it outside training mode.
- **Frame advance** has its own pieces: `RequestFrameAdvance`,
  `SetAllowFrameAdvance`, `IsFrameAdvanceAllowed`,
  `SingleFrameAdvanceRequested`, `UNewPauseMenu::OnFrameAdvance`, and a
  `URivalsPauseMenuMessage` reliable message, which probably carries pause
  and frame advance to the server.
- Input actions `SaveStateShortcut` / `LoadStateShortcut` exist.

`snapnet_client_send_reliable_message(client, local_player, type, data,
size)` sends one.

**Captured in training mode** (proxy logging of registration and sends):

- 35 reliable message types, registered in the same order for the server's
  and the client's registry. `RivalsSaveStateMessage` was type 25 and
  `RivalsPauseMenuMessage` type 19. The proxy reads the index at
  registration instead of hard-coding it.
- Save state: type 25, 1 byte, `08`. Load state: type 25, 1 byte, `88`.
  Both were sent by local player 0, slot 0. Other slots weren't captured.
- **Pause and frame advance sent no message at all**, and the frame loop
  kept running at 60/s while paused. So training mode pauses inside the
  simulation itself, probably through a pause/advance bit in the player
  input that the simulation only obeys when frame advance is allowed
  (`bAllowFrameAdvance`). Enabling that in versus needs that flag found
  and set; not done yet.

The proxy now sends the save/load message itself in versus (Num7 / Num8).

### Frame advance: the SnapNet plugin's single-frame advance

Reflection data (`tools/reflect.py`: native function tables are
`{name, exec thunk}` pairs) and the thunks (`tools/dis.py`):

| Function | Implementation |
| --- | --- |
| Rivals `SetAllowFrameAdvance(b)` | `obj+0x633 = b` |
| Rivals `IsFrameAdvanceAllowed()` | `+0x633`, false if the game state looks online (`+0x16d8`, `+0x4e0`) |
| Rivals `ToggleFrameAdvance(b)` / `IsFrameAdvanceEnabled` | `+0x2a5` |
| Rivals `TogglePaused` | flips `+0x2a2` |
| SnapNet plugin `SetSingleFrameAdvanceEnabled(b)` | `subsystem+0xf9 = b`, if allowed |
| SnapNet plugin `RequestFrameAdvance()` | `subsystem+0xfa = 1` |

The Rivals side only gates the UI. The work is done by the plugin's
world tick (`0x146489020`): each frame it checks whether single-frame
advance is allowed (server running in-process, client connected over
loopback, no networked clients), stores the result in `+0xf8`, and:

- while enabled, sets the Unreal world's **time dilation**
  (world settings `+0x3e8`) to 0, pausing the whole world evenly,
- for a request (`+0xfa`), sets the time dilation so the next world frame
  covers exactly one tick, then clears the request,
- when disabled again, sets the time dilation back to 1.

That's why it's smooth while the proxy's own stepping (SnapNet stepped
under a running world) stuttered. A local versus match passes the check,
so the proxy only has to set `+0xf9` and `+0xfa`.

Finding the subsystem: its getter needs the game instance, so instead the
proxy scans the game thread's stack (from inside its SnapNet hooks, which
run under the plugin's tick) for an object where `+0xf0 → +0x130` is the
SnapNet server and `+0x60 → +0x90` is the SnapNet client. If that fails,
Num9 falls back to the proxy's own stepping.

### Hitbox display (training mode's "Show hitboxes")

Strings `SetDebugDrawHitboxes`, `BP_ShowHitboxesRow`,
`BP_TrainingMenuRow_Hitboxes`, then `tools/reflect.py`: the native table at
`0x14b36fd00` (with `SaveState`, `LoadState`, `SetPaused`, `IsTrainingMode`,
`SetAllowFrameAdvance`, …) belongs to **`URivalsGameInstance`** (its
`StaticClass` at `0x146536700` registers `L"RivalsGameInstance"`, size
`0x728`; the cached `UClass*` is at `0x14d0eb218`). Its debug-draw setters
each just store a bool:

| UFunction | Writes |
| --- | --- |
| `SetDebugDrawStageCollision` | `+0x299` |
| `SetDebugDrawDi` | `+0x29a` |
| `SetDebugDrawHitboxes` | `+0x29b` |
| `SetDebugDrawItemGrabBoxes` | `+0x29c` |

Readers: each character's tick (`0x1466e44c1`) gets the game instance as
`GetWorld()->OwningGameInstance` (`0x1432ba940`: world `+0x228`), casts it
with the fast IsA, draws DI lines / grab boxes / collision from the flags,
and passes it to the hitbox renderer (`0x1466f5130`), which draws while
`+0x29b` is set and `+0x2ae` is clear and hides every box otherwise.
Articles do the same (`0x14668aad4`). **None of this checks for training
mode.** Only the menu's `ToggleDebugDrawing` (`0x1465e8390`) is gated, by
the same `+0x633` "frame advance allowed" flag and online checks as frame
advance.

So the tool writes `+0x29b` itself (`UpdateDebugDraw` in `proxy.cpp`, on
the game thread each frame). It reaches the game instance from the SnapNet
subsystem it already has: the subsystem's outer, or that world's
`OwningGameInstance`, accepted only if Unreal's IsA says it's a
`URivalsGameInstance` (`UObjectBase`: class `+0x10`, outer `+0x20`;
`UStruct` base chain `+0x30`, depth `+0x38`). The game instance lives for
the whole session, so the setting carries across matches. Confirmed in a
local versus match.

**DI lines (`+0x29a`): tried and taken out.** Setting the flag the same way
had no visible effect in a versus test (the log confirmed the write). The
character tick calls the DI drawing (`0x1466dd180`) only for a character
that passes `0x1466b48a0`: state byte `+0x2e04` in 0x1b-0x1c or 0x1f-0x23
(most likely the hitstun states minus the two landing ones), or 0x61-0x62
by asking the character's script. It also needs `+0x2f2c == 0` and the
movement component's (`+0x2a8`) virtual `+0x158` to return more than 0. The
lines go to the world line batcher (`world+0xf0`, type 0) with lifetime -1,
so they last one frame, and may not survive pausing. Not yet known which
condition kept them from showing.

## Save states on disk

`FRivalsRegistry::SaveState(registry, world, slot, view)` (`0x14664dcc0`)
keeps 10 slots at `registry+0x50`, 0x48 bytes each (slot -1 is a scratch
slot at `registry+0x8`):

| Offset | Contents |
| --- | --- |
| `+0x00` | SnapNet bitwriter holding every entity's serialized state |
| `+0x08` | 0x30 bytes of camera/view |
| `+0x38` | `TArray` of entity records `{int32 id, pad, UClass* class, int32 owner, pad}` (0x18 bytes) |

`LoadState` (`0x14664d1e0`) destroys entities that aren't listed, reuses
or spawns the rest by class and owner (`0x146494bd0`; the class must be a
registered SnapNet entity class), deserializes them from the bits and
restores the camera.

A `.r2state` file holds the same data with class **names** instead of
pointers (`FName::ToString`, `0x1420916c0`, on the class's `FName` at
`+0x18`), plus the game exe's build stamp; a file from another build is
refused. The proxy:

- **finds the slot** by hooking `snapnet_bitwriter_create`: when the
  return address is `SaveState`'s first call (`0x14664dd6a`), its registry
  argument and slot record are at fixed offsets in its frame
  (return-address slot + `0x1e8` / `+0x78`);
- **saves** by sending the game's save message (slot 0), then adding that
  slot, in the `.r2state` format, to the open project on the next frame;
- **loads** by first saving (to find the registry and this match's
  classes), then writing the file into slot 0 and sending the game's load
  message. Bits go in through SnapNet's own bitwriter; a bigger entity
  array comes from the game's allocator (`GMalloc`, `0x14ce0a270`,
  `Malloc` at vtable `+0x28`; `FMemory::Free` is `0x141f33070`) because
  the game frees it later. Class names map back to classes through the
  entity class registry (a `TMap<UClass*, int32>` behind the SnapNet
  server or client wrapper, validated before use) or, failing that, the
  classes alive in the match.

**Saving and loading while paused.** At first both only happened on the
next frame advance. `snapnet_client_send_reliable_message` only queues the
message on the client's transport (`client+0x778`, channel 0). The
transport is flushed (`0x18009c010`: transport `+0x10`, vtable `+0x18`) by
`snapnet_client_run_input` after it sends an input update, and it only does
that when it samples an input frame. While paused nothing is sampled, and a
loopback connection never counts as interrupted (the other case that
sends). The server side doesn't wait: every `snapnet_server_run`, tick or
not, reads each client's channels first, and reliable messages go straight
to the game's callback (`server+0x590`, the plugin's `0x146496a50`), which
builds the message and calls its handler (vtable `+0x2a0`; for
`URivalsSaveStateMessage` that's `0x14687c530`). So the proxy flushes the
transport right after sending, and the save or load happens on the server's
next run, without a frame advance.

**Only during a match.** Saving or loading on a menu or while the match is
still loading isn't safe, so both are refused unless a match is really
running (`TasMatchRunning` in `proxy.cpp`). `URivalsGameInstance+0x38d` is
the session state, `ERivalsSessionState`: 0 None, 1 CharacterSelect,
2 StageSelect, 3 VersusScreen (the stage and characters load here),
4 Gameplay, 5 Results. It's copied from the simulation every frame
(`0x14667d610`). The tool requires Gameplay and, like the game's own
`CanPause` (which also wants the match's frame counter at 10 or more), 10
server frames since Gameplay began. On the main menu there's no SnapNet
session, so `snapnet_client_run_input` stops being called; a state not
refreshed for a second counts as no match. Requests are refused right away
(the message shows at once) and checked again on the game thread.

**Entity classes across matches.** Loading writes each entity's `UClass*`
into the slot, looked up by name in a table built from the entity class
registry and the classes in fresh saves. The table used to be rebuilt only
when the registry's address changed, but `FRivalsRegistry` lives inside the
game instance (`+0x508`), so it never did: after a new match, a load could
hand the game a class pointer from an earlier match that had been freed, and
the game crashed soon after (often seconds later). The piano roll's constant
loads made it frequent. Now a new match (`snapnet_client_create`) marks the
table stale so the next save rebuilds it, and every class is checked to
still carry its name right before it's written into the slot.

**Crash logging.** A vectored exception handler logs any access violation,
illegal instruction, stack overflow or heap corruption that isn't one of the
tool's own guarded reads (`SafeCopy`, `FName::ToString` on unknown objects:
they mark themselves with `TasExpectFaults`), with the faulting thread's
stack unwound from the exception context (`RtlVirtualUnwind`). Game exe
frames are also printed at the preferred base, ready for `tools/dis.py`. It
only logs; the game's own crash handling (Sentry) runs as before. The
previous session's log is kept as `proxy.previous.log`.

**Match frame.** SnapNet's server frame (`server+0x8d4`) only counts up;
loading a state doesn't rewind it. The proxy shows a match frame = server
frame - offset. A save records the match frame when `SaveState` runs; a
load sets the offset when `LoadState` runs (its first SnapNet call,
`snapnet_bitreader_create`, returns to `0x14664d617`), so loading a state
saved at 1800 shows 1800 again.

**Frame 0 is the first frame of gameplay.** The SnapNet session (and its
server frame) starts when local versus is entered, at character select, and
carries on through stage select, the Versus screen (loading) and every game
of the set; a new session only comes with a new local versus. So the proxy
zeroes the offset when the session state (`URivalsGameInstance+0x38d`)
becomes Gameplay, and treats that as a new match (`project::OnNewMatch`).
Outside gameplay the match frame is -1, so nothing is recorded and no state
is saved. Earlier versions counted from character select (about 2,600
frames before gameplay in a typical session); their projects still work,
because loading a state sets the offset from the state's own frame. On a
game build the tool doesn't recognize, the session state can't be read, and
frames count from the session's start as before.

## TAS projects (`.r2m`)

A project holds one TAS: its movie, the read-only / read+write mode, and
its workflow (`proxy/project.cpp`; the file layout is in `proxy/project.h`).
One project is always open: the last one used
(`%LOCALAPPDATA%\Rivals2TAS\last_project.txt`), else
`Documents\Rivals 2 TAS\Untitled.r2m`.

### Two workflows over one movie

The first version followed the classic re-recording model (Dolphin, FCEUX,
BizHawk without TAStudio; see TASVideos'
[Laws of TAS: On Savestates](https://tasvideos.org/LawsOfTAS/OnSavestates)).
The piano roll needed a different one (BizHawk's TAStudio). Each has its
strengths, so a project picks one (`project::Workflow`, the `FLOW` chunk)
and the two never see each other's save states. Both edit the same
`g_project.movie`, and the bookkeeping that keeps each workflow's states
honest runs whichever is active.

Shared by both:

- **The movie** is every player's input on every match frame, recorded
  from the server simulation's `snapnet_simulation_get_input` (after the
  overlay's or playback's rewrite), so it's what the match actually ran on.
- **Following the movie.** The tool keeps the current match's **timeline**
  (the inputs it actually ran on). The match follows the movie from loading
  one of the workflow's states (or from the start of a match with an empty
  movie) until it plays a frame differently. A new match on a project that
  has a movie leaves it alone until a state is loaded (match frames restart
  every match, so a new match lines up with the movie's frame numbers but
  not its inputs).
- **Read-only** feeds the movie's inputs in while the match follows it
  (`playback::Apply`).

**Classic** (versions 1 and 2 of the file were classic only, and open as
classic unchanged):

- Every save state (`STAT`) keeps the input history that led to it (frames
  0 to its frame). `project::StateTree()` derives the branches from those:
  a state's parent is the latest-frame state whose history is the start of
  its own; the same check against the encoded movie marks the states the
  movie passes through (rechecked at most every 300 ms). `proxy/timeline.cpp`
  draws it with GDI+ as a tidy tree (leaves take columns in depth-first
  order, parents center over their children), fitted or zoomed and panned.
- Read+write: loading a state makes its history the movie
  (`JoinMovieLocked`); recording continues from its frame and drops the
  movie's later frames (`PutTruncate`). Switching to read+write during
  playback takes over at the current frame the same way.
- Read-only: loading a state plays the movie on from its frame; the state
  has to be on the movie's timeline, else the load is refused before the
  game loads anything.
- **Playing a branch** (right-click in the tree, `playback::PlayBranch`):
  read-only, but the playback source is the clicked state's own saved inputs
  instead of the movie, from an earlier state on that branch (the selected
  one if it's an ancestor, else the branch's first state). It ends at the
  next load, mode switch, match or project.

**Piano roll:**

- Recording overwrites the frame being played (`Put`) and keeps the frames
  after it, like TAStudio's recording mode. Past the movie's end in
  read-only the movie is still the start of the timeline, so switching to
  read+write there appends what was played and recording carries on.
- **Anchors** (automatic save states, `ANCH`): while the match follows the
  movie and within it, the game thread saves one whenever there's none in
  the last 10 frames (`kAnchorInterval`), quietly, through the same save
  path as a branch. They live in a `std::map<frame, .r2state bytes>` (about
  3.5 KB each: an 8-minute movie is about 10 MB in memory). Any change to
  the movie at frame F, in either workflow (an edit, a re-recorded input, a
  classic load that cuts the movie), drops the anchors from F on: an anchor
  saved at match frame F already includes frame F's inputs. Only about one a
  second is written to the file (`kFileAnchorSpacing`, 60 frames).
- **Branches** (`BRCH`) are explicit: a name, the frame and save state they
  were made at, and the whole movie (encoded) at that moment. Loading one
  makes it the movie when the game's `LoadState` runs, keeps the anchors
  before the first frame where the two movies differ, and adds the branch's
  state as an anchor. If the current movie isn't identical to some branch's,
  it's kept first as a new branch (with the latest anchor as its save
  state), so a load never loses work.
- **Going to a frame** (`playback::SeekTo`): pause, load the latest anchor at
  or before the frame, and when its `LoadState` runs queue `frame - anchor`
  steps on the game's frame advance (`TasStep`, one per rendered frame): at
  most 9 with anchors every 10 frames.

**Switching classic to piano roll** (`project::SwitchToPianoRoll`) lets the
user pick the movie: as it is, or the branch to a classic state (that
state's inputs, up to its frame, become the movie). Movie work no branch
holds is first kept as a piano roll branch (with the latest classic state on
it as its save state). Then every classic state whose inputs are the start
of the movie is copied in as an anchor, so going to a frame works at once;
the classic states themselves aren't touched. Piano roll to classic just
switches: the movie stays, and classic states off it show as such in the
tree.

Why not one model: per-state input copies made up most of a classic
project's size (a state 4 minutes in carries 40-85 KB of inputs against
3-4 KB of game data), which doesn't scale to a save state every 10 frames;
and the piano roll's "keep the frames after an edit" is the opposite of
classic re-recording's "a new take replaces the rest".

**Storage.** Input logs store, per frame, only the players whose input
changed from the frame before, so idle or held input is a byte a frame
(2.5-6 bytes a frame in real projects). In memory the movie and timeline are
decoded; save states' histories and branches stay encoded. Encoded logs also make "log A is the start
of log B" a byte-prefix check after the 5-byte header, since each frame's
bytes depend only on that frame and the ones before.

**Saving.** A new save state or branch is written right away, everything
else every 5 seconds, and the open project before switching to another. Writes go to
`<file>.saving` and are then swapped in, so a crash mid-write can't leave a
half-written project. Opening a project also writes `<file>.bak` as it was.

### Playback

`proxy/playback.cpp`: in read-only, while the match follows the movie,
every player's input on each frame is replaced by the movie's. Two places,
both keyed by frame:

- the **server simulation's read** (`snapnet_simulation_get_input`,
  rewritten in place as for the overlay): what the match actually runs on.
- the **client's input sampler**, so the client's prediction (what's on
  screen) agrees and doesn't keep correcting. SnapNet hands the sampler an
  input record (`0x58` bytes, bitwriter first) whose frame number is at
  `+0x40` (`FUN_18007ca20` / `FUN_180081f20` in `SnapNetCore.dll`). Client
  input frames and server frames share one numbering (a pause logged
  client input frame 1394 against server frame 1394), so the record's frame
  goes through the same match-frame offset.

## Player input

**Sampling.** `snapnet_client_create`'s second argument holds the client
callbacks; `[3]` is `input_sample_function` (the game's `0x146463160`),
copied to `client+0x118`. The client calls it once per local player per
input frame: `int sample(bitwriter*, int local_player, void* user)`. The
proxy swaps in a wrapper there. Inputs set in the overlay are written by
that wrapper, so the server and the client's prediction see the same thing.

**Player 2.** A local match has four local players on the one client
(`send_reliable_message` shows local players 0–3 at match start, and the
server's `snapnet_simulation_get_input` has players 0–3 too). The overlay
assumes local player `n` is simulation player `n`, which holds for a single
local client, and overrides players 0 and 1 the same way (sampler and
stored input). A CPU's moves come from its AI in the simulation, so
overriding a CPU slot's input probably does nothing: player 2 needs to be a
human slot. While the overlay is shown (F1), both players are always
driven by their panels; there's no per-player switch back to the
controller.

**Panels.** Each overlay panel is its own layered, topmost,
`WS_EX_NOACTIVATE` popup (the game keeps focus, so the hotkeys work). The
ImGui-style chrome is drawn by the overlay itself: moving and resizing use
mouse capture rather than Windows' own move/size loop, which could take
focus from the game, and the 50 ms layout timer then keeps each panel at its
offset from the game window's client corner. Positions and sizes are in
DPI-independent units.

**Piano roll** (`proxy/pianoroll.cpp`, hosted by the overlay). It edits the
project's movie directly: `project::EditMovie` sets one player's input on
one frame and keeps the frames after it; a frame past the end extends the
movie with neutral frames (the last frame's input with
`inputs::Neutralize`: no action bits, axes at rest, control-settings bits
kept). Every edit drops the anchors from its frame on. Editing first calls
`playback::BeforeEdit`, which switches read+write to read-only, since
recording would overwrite the edits as the match reaches them. Green marks in
the frame column are anchors; orange dots, branches.

The input layout helpers (`GetAxis`, `PutAxis`, the action bits) moved to
`proxy/inputs.h` so the overlay, the piano roll and the project share them.

**Hotkeys** (`proxy/hotkeys.cpp`) are polled with `GetAsyncKeyState` every
2 ms on their own thread, only while a game window is in front, and fire
when the key goes down with exactly the binding's Ctrl/Shift/Alt. Because
the panels never take focus, the Settings panel can't get key messages for
rebinding; instead a capture flag makes the hotkey thread watch every
virtual key (skipping keys already held when it started, modifiers and
mouse buttons) and bind the first new press. Bindings live in
`hotkeys.ini` as virtual-key codes. Show/hide panels can't be left without
a key.

But the client samples a few frames ahead of the server (its lead), so a
sample-only rewrite landed each overlay change that many frame advances
late: in testing, ticking Jump did nothing, then Attack jumped, then Strong
attacked. So the overlay also rewrites the stored input in place as each
simulation reads it (`snapnet_simulation_get_input`, then
`bitreader_init` on the same bits), so the frame being simulated gets
what's set now. In place, so the previous-frame input agrees and a held
button stays one press.

**Bitwriter.** MSB-first. `seek()` flushes pending bits into the buffer
(`get_data`), `get_length` is in bits. Reading the game's sample: `seek(0)`,
read; rewriting: `set_length(0)`, then `bitwriter_copy` from a
`bitreader_init`'d buffer.

**Format** (147 bits). These are the game's *actions*, after button
bindings, not raw buttons, except the sticks and triggers.

**Analog axes (bits 0–71, in stream order).** Eight 9-bit axes, written
MSB-first like everything else: a 0 bit, a sign bit (1 = positive or
zero), then a 7-bit magnitude, so −127..127. Re-encoding the axes of all
622 captured controller samples this way gives back the exact bytes (two
differ only in a "−0" from a stick resting a hair below center).

| Axis | Stream bits | Meaning |
| --- | --- | --- |
| 0, 1 | 0–17 | Left stick X (right +), Y (up +) |
| 2, 3 | 18–35 | Right stick X, Y |
| 4, 5 | 36–53 | Left, right trigger (0..127) |
| 6, 7 | 54–71 | The left stick again (always equal to axes 0, 1) |

**The right stick is sent raw.** In the capture, pushing it moved only
axes 2 and 3; no action bit changed. So the game turns it into aerials,
strongs, specials and so on itself, in the simulation, from the player's
right-stick setting (`BP_rightStickMode`, `BP_RightStickThreshold`,
per-direction rebinding in the settings UI). The overlay just writes the
axes, and whatever the player has set applies, so a full drift with a
right-stick back air works the same as with a real controller. Which way
is up for the right stick's Y is assumed to match the left stick (the
capture only had pushes to one side).

The overlay used to write these bits from a fit made on a byte-by-byte
relabelling (LSB-first within each byte). The fit put the left stick's
low bits in the wrong place for most values, and read one low bit of the
left stick Y as "right stick drift". The 9-bit view replaced it.

**Action bits (72–95)** are numbered LSB-first within each byte, which is
just a labelling of the raw bytes (bit `n` is byte `n / 8`, mask
`1 << n % 8`):

| Bits | Meaning |
| --- | --- |
| 72 / 74 / 78 / 92 | Hard flick right / left / down / up |
| 73 Parry, 75 Grab, 76 Jump, 79 Attack, 81 Strong, 82 Special, 86 Shield (right trigger), 87 Shield (left trigger), 93 Taunt 1, 95 Taunt 2 | Actions (from two labelled captures) |
| 80, 90, 94 | Not identified yet (not the right stick: it doesn't use action bits) |
| 96–146 | Control settings (tap-jump etc.), left as the game wrote them |

The first labelled capture was read one button off: two presses of bit 90
came just before the ordered presses, so 90 was taken for Jump and every
label after it shifted (the overlay's Jump did nothing, Attack jumped,
Strong attacked). A second ordered capture (Jump, Attack, Strong, Special,
Shield, Parry, Grab, Taunt, slow and spaced) gave 76, 79, 81, 82, 86, 73,
75, 93, and the first capture fits the same labels.

Bits 104 and 120–121 (`31 01 03` vs `30 01 00` in bytes 13–15) flip
during a match on their own, so they're state, not a control profile.
The action bits don't follow `ERivalsBufferedInputAction`'s order.

## Approach: hooks on the game's SnapNet calls

The hooks are `Hook_<name>` functions in `proxy/proxy.cpp`, one for each
function listed in `proxy/hooks.inc`. They're attached by injection
(`proxy/inject_main.cpp` → `Rivals2TAS.dll`, loaded by `Rivals2TAS.exe`); no
game files change.

(An earlier build could also be installed as a proxy `SnapNetCore.dll` in
the game folder, forwarding every other export to the renamed real DLL. It
was removed: one way to attach is simpler to keep working, and nothing
needs installing.)

**Injection.** The game delay-loads
`SnapNetCore.dll`, so each call goes through a pointer slot in the exe's
delay-load import address table (writable `.data`). `inject_main.cpp` walks
the delay-load (and normal) import descriptors, finds the slots of the
hooked functions, and rewrites them to the hooks. It works whether or not
SnapNet has loaded: an unresolved slot holds a stub that would load+resolve
on first call, and the hook does the same through `GetProcAddress`. A
100 ms thread re-checks the slots in case the game's delay-load resolver
overwrites one after it was hooked, and once SnapNet is loaded it also
turns `snapnet_client_connect` itself into `ret`. The DLL pins itself
(`GET_MODULE_HANDLE_EX_FLAG_PIN`) so it never unloads.

Late attach: SnapNet's session starts when local versus is entered (before
character select), and `snapnet_client_create` plus the reliable message
registrations happen then. Loaded after that, the tool missed both, so
first time it saw a run: frame advance worked but save states ("No match
running": no message type) and the overlay's inputs (sampler not hooked)
didn't. The `client_run_input` hook now catches up: it hooks the sampler
at `client+0x118` if it isn't already, and looks `RivalsSaveStateMessage`
up by name in the client's registry. Layout, from
`snapnet_client_send_reliable_message` and
`snapnet_registry_register_reliable_message`: `client+0x4f8` = registry;
`registry+0x60` = message table (`+0x08` entries, `+0x18` entry size,
`+0x24` count); an entry's index is its type, its first field the name.

`Rivals2TAS.exe` (`loader/tas.cpp`) injects it: `VirtualAllocEx` the DLL
path, `CreateRemoteThread` on `LoadLibraryW`. `loader/remote.h` holds the
process/module/export helpers shared with `Rivals2Offline.exe`. Verified on
a stand-in that delay-loads the real SnapNet DLL exactly as the game does:
all 14 hooked slots were redirected into `Rivals2TAS.dll`, a non-hooked
slot was left pointing at SnapNet, `snapnet_client_connect` was refused and
its first byte became `c3`. **AV note:** runtime DLL injection
(`CreateRemoteThread` + `LoadLibrary`) is a malware/cheat heuristic;
Malwarebytes flagged `Rivals2TAS.exe` as `Malware.Heuristic.2518` (the DLLs
weren't flagged). The injector needs an AV exclusion.

Build gotcha on this PC: devkitPro's MSYS tools come first on PATH, even
in a Developer PowerShell, so a bare `python`, `cmd` or `cmake` runs the
MSYS version. MSYS CMake can't use MSVC (`CMakeLists.txt` stops with an
error), so the build runs Visual Studio's own CMake by its full path, and
`tools\tas.cmd` uses `py`. The build uses the static C runtime
(`CMAKE_MSVC_RUNTIME_LIBRARY`), like the old script's plain `cl` did, so
the programs don't need the Visual C++ redistributable.

## Offline-only

The tool must never work in online matches. It refuses
`snapnet_client_connect`, the online connect (it logs `BLOCKED` and never
calls the real function), so an online match never starts connecting; it
also patches the function itself to `ret`. Local matches
use `snapnet_client_connect_loopback`, which is untouched. Any client-side
tool can be modified by someone determined; this stops casual misuse. A
Windows Firewall outbound rule for `Rivals2-Win64-Shipping.exe` is a
stronger, optional second layer. It needs admin rights, so the user adds
it, not the tool.

`loader/offline.cpp` (`Rivals2Offline.exe`) applies the block live without
loading the tool or touching files: it opens the game process, finds the
loaded `SnapNetCore.dll`, reads `snapnet_client_connect`'s address from the
module's export table in the game's memory, and writes `0xC3` (`ret`; the
function returns void) over its first byte. SnapNet is delay-loaded, so it
polls until the module appears. Tested on a stand-in process that loads the
real DLL: the connect function's first byte went from `48` to `c3`, and
`snapnet_client_connect_loopback` was untouched. `Rivals2TAS.exe` does the
same after loading the tool, so a session set up with either exe is
offline-blocked even if its hook hasn't fired yet.

## Updating for a new game patch

Only a handful of things in the tool are tied to one build of
`Rivals2-Win64-Shipping.exe`. Everything else goes through
`SnapNetCore.dll`'s exports (the hooks, the online block), which a game
patch hasn't changed so far. The tool compares the exe's PE
`TimeDateStamp` with `kTasGameBuild` (`proxy/shared.h`) and, on any other
build, turns save states and hitboxes off (the log says so) instead of
calling stale addresses. Frame advance and the input panels don't depend on
it.

| What | Where in the tool | 2026-11-20 patch (`2a71c276`) | Early November (`7088720e`) | How to find it |
| --- | --- | --- | --- | --- |
| Build stamp | `kTasGameBuild` | `0x2a71c276` | `0x7088720e` | PE header `TimeDateStamp` |
| `SaveState` → `bitwriter_create` return | `kRvaSaveStateCreateReturn` | `0x1466c155a` (in `0x1466c14b0`) | `0x14664dd6a` | `xref.py` on `FRivalsRegistry::SaveState( %d )`; the instruction after its first `snapnet_bitwriter_create` call |
| `LoadState` → `bitreader_create` return | `kRvaLoadStateCreateReturn` | `0x1466c0e07` (in `0x1466c09d0`) | `0x14664d617` | `xref.py` on `FRivalsRegistry::LoadState( %d )`; after its `snapnet_bitreader_create` call |
| `SaveState` frame offsets | `kFrameRegistry`, `kFrameSlot` | `0x1e8`, `0x78` (unchanged) | same | prologue: 7 pushes + `sub rsp, 0x1a0`; slot pointer stored at `[rsp+0x70]` |
| `FName::ToString` | `kRvaFNameToString` | `0x1420ffbe0` | `0x1420916c0` | `SaveState`'s log block: `mov rcx, [rdi+0x18]` … `call` |
| `FMemory::Free` | `kRvaFMemoryFree` | `0x141fa1550` | `0x141f33070` | bytes `48 85 C9 74 ?? 53 48 83 EC 20 48 8B D9 48 8B 0D` |
| `GMalloc` | `kRvaGMalloc` | `0x14cedaaf0` | `0x14ce0a270` | the global `FMemory::Free` loads |
| `URivalsGameInstance` cached `UClass*` | `kRivalsGameInstanceClass` | RVA `0xd1bb8f8` (StaticClass `0x1465ada30`, size `0x730`) | RVA `0xd0eb218` (size `0x728`) | `xref.py` on `RivalsGameInstance` |
| Hitbox flag | `kDrawHitboxes` | `+0x2a3` (renderer `0x14676a6a9` also checks `+0x2b6`) | `+0x29b` (`+0x2ae`) | `reflect.py SetDebugDrawHitboxes`: the thunk calls a one-line setter |
| SnapNet subsystem fields | `kSubsystem*` | `+0x60→+0x90`, `+0xf0→+0x130`, `+0xf8..0xfa` (unchanged) | same | `reflect.py SetSingleFrameAdvanceEnabled` / `RequestFrameAdvance` |
| World → game instance | `kWorldGameInstance` | `+0x228` (unchanged; `0x143328ff0`) | same | the call right before each `StaticClass` + IsA in the character code |
| Session state | `kSessionState` | `+0x38d` on the game instance (`GetSessionState`; `CanPause` `0x146643340`) | not checked | `reflect.py GetSessionState`; `enum.py ERivalsSessionState` |
| Save-state message fields | handler | `+0x38`, `+0x50`, `+0x74` (unchanged; `0x1468f6e50`) | same | `xref.py` on the "save/load state in online match!" log |

The 2026-11-20 patch moved every game function and grew
`URivalsGameInstance` by 8 bytes, which shifted its debug-draw flags (and
`+0x633` "frame advance allowed", now presumably `+0x63b`, which the tool
doesn't use). `.r2state` files and project states from the earlier build
are refused ("saved on a different game version").
