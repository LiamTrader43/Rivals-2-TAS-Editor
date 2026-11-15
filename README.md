# Rivals 2 TAS Editor

A tool-assisted speedrun/superplay (TAS) editor for **Rivals of Aether II**.
Pause the game, step it one frame at a time, set each player's exact inputs,
save and load states, and build a movie of frame-perfect inputs that you can
branch, rewind and play back.

![The Branches panel](docs/timeline.png)

> **Offline only.** While the tool is attached, online matches can't
> connect. It's built for local matches and training mode, so it can't be
> used to cheat online.

## Features

- **Frame advance** using the game's own smooth single-frame advance.
- **Input panels for players 1 and 2**: both sticks, every button, and
  directional flicks. The right stick uses your own right-stick setting
  (aerials in a direction while drifting, and so on).
- **Instant save states** (work while paused), kept in a project file so
  they last between sessions.
- **Movies** that work like Dolphin's and BizHawk's: record in read+write,
  watch in read-only, take over at any frame.
- **Branches view**: every save state as a tree, with zoom and pan. Click to
  select, double-click to load, right-click to play a branch.
- **Projects (`.r2m`)**: one file per TAS (movie, states, mode), saved
  automatically.
- **Hitboxes in any local match**: training mode's "Show hitboxes", in
  versus too.
- **Overlay panels** you can move, collapse and resize, like ImGui windows.
- **Command-line controller** (`tools\tas.cmd`) for scripting steps, loads
  and playback.

## Requirements

- Windows 10 or 11, 64-bit.
- Rivals of Aether II (Steam), in **windowed or borderless** mode (the
  overlay can't draw over exclusive fullscreen).
- A number pad with **Num Lock on** for the hotkeys.
- To build it: Visual Studio with the **Desktop development with C++**
  workload (it includes CMake).
- For the [command-line controller](#command-line-controller) only:
  Python 3 with the Windows launcher (`py`).

## Getting started

1. **Build** with CMake. Open a **Developer PowerShell for VS** (from the
   Start menu), go to this folder, and run:

   ```powershell
   cmake -B build
   cmake --build build --config Release
   ```

   It produces `Rivals2TAS.exe`, `Rivals2TAS.dll` and `Rivals2Offline.exe`
   in `build\bin\`. You can also open the folder in Visual Studio (File >
   Open > Folder), which picks up `CMakeLists.txt` on its own.

   If `cmake --version` doesn't end in `-msvc`, another CMake comes first
   on your PATH (devkitPro's MSYS one, for example) and can't build this.
   Run Visual Studio's instead:
   `& "C:\Program Files\Microsoft Visual Studio\18\Community\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe"`
   with the same arguments (adjust the path for your Visual Studio
   version and edition).

2. **Run `build\bin\Rivals2TAS.exe`.** Any time works: before starting the
   game, at a menu, or mid-match. It loads the tool into the running game
   (or waits for it to start) and blocks online play. Nothing on disk is
   changed, and it lasts until the game closes. `Rivals2TAS.exe --watch`
   keeps running and loads the tool into every launch.

3. **Start a local match**: training mode or a local versus match.

4. Press **Num5** to show the overlay and **Num9** to pause.

> **Antivirus:** because it loads a DLL into another process,
> `Rivals2TAS.exe` can be flagged as a heuristic (Malwarebytes calls it
> `Malware.Heuristic.2518`). Add an exclusion for it. The DLL itself isn't
> flagged.

## Your first TAS

1. Start a match, press **Num9** to pause, and **Num5** to show the panels.
2. Press **Num7** to save a state at the start. Saving and loading happen
   right away, even while paused.
3. In the **Player 1** panel, drag the stick pad and click the buttons you
   want held on the next frame, then press **Num9** to advance one frame.
   Repeat. Player 2 works the same way in their panel.
4. Made a mistake? Press **Num8** to load the selected state and play it
   again. In read+write mode (the default), what you play from there
   replaces the movie after that point.
5. Save more states as you go (**Num7**). Each one remembers the inputs
   that led to it, so going back to an earlier state and trying something
   else never loses the later one: it shows up as a new branch in the
   **Branches** panel.
6. To watch the result, switch to **read-only** (**Num4**) and load the
   first state (double-click it in the Branches panel). The movie plays
   back from there, and **Num9** still steps it frame by frame.

## Controls

With Num Lock on and the game window focused:

| Key | Action |
| --- | --- |
| **Num9** | Pause; once paused, advance one frame per press |
| **Num6** | Resume |
| **Num7** | Save a new state |
| **Num8** | Load the selected state |
| **Num4** | Switch between read-only and read+write |
| **Num5** | Show/hide the overlay (all panels) |

## The overlay

Num5 shows four panels over the game. They're only visible while the game
is in front, and clicking them never takes focus from the game, so the
hotkeys keep working.

| Panel | What it does |
| --- | --- |
| **Player 1**, **Player 2** | That player's inputs for the next frames: left and right stick pads, buttons (Jump, Attack, Special, Strong, Shield, Parry, Grab, Taunt 1, Taunt 2) and Flick (hard stick directions). Shows the real controller's input too. |
| **Save states & file** | **Hitboxes** on/off, **Reset layout**, the project (New, Open, Save, Save as), the save states (`<` `>` to pick, New, Load), the read-only/read+write switch, and status messages. |
| **Branches** | The save states as a tree. See [Branches](#branches). |

**While the overlay is shown, both players' inputs come from their panels,
not their controllers.** Hide it with Num5 to play with the controllers
again.

- **Sticks**: drag a pad to set it (it snaps to the center and the edges);
  right-click a pad to center it. **Clear all** resets the panel.
- **Right stick**: the game applies your right-stick setting, so the pad
  does whatever your right stick does in game.
- **Player 2** has to be a human player in the match (a joined controller;
  a virtual controller is fine), not a CPU.
- **Hitboxes** turns on training mode's hitbox display in any local match,
  versus included. It shows "(no match)" until a match has started, and
  stays on between matches until you turn it off.

**Moving panels around**, like ImGui windows:

- **Drag the title bar** to move a panel.
- **Click the arrow** (or double-click the title) to collapse it to just
  its title bar.
- **Drag the bottom-right corner** to resize it. The player and save-state
  panels zoom with their size; the Branches panel gets more room for the
  tree.
- Clicking a panel brings it to the front.

Where the panels are is remembered between sessions, relative to the game
window. **Reset layout** puts them back to the default.

## Projects (`.r2m`)

A project file holds one TAS: its movie, its save states and the mode. Only
the open project's states are listed, so each TAS keeps its own.

- Use **New**, **Open**, **Save** and **Save as** in the Save states & file
  panel.
- Projects save themselves: save states right away, the movie every 5
  seconds, and before switching projects.
- The last project reopens next time. The first one is
  `Documents\Rivals 2 TAS\Untitled.r2m`.
- Opening a project also writes `<name>.r2m.bak`, a copy as it was when
  opened.
- Save states only load in the same game version and match setup they
  were made in.
- Older loose save states (`.r2state` files in
  `%LOCALAPPDATA%\Rivals2TAS\states\`) can be added to a project: click
  **Open** and choose "Save states" as the file type.

### Movie and modes

- **The movie** is every player's input on every frame.
- **Every save state keeps a copy of the inputs that led to it.**
- **Read+write** (recording, the default): loading a state makes its inputs
  the movie, and what you play from there is recorded onto it. The movie's
  later frames are dropped, but other save states keep theirs: load a later
  state again and its whole timeline comes back.
- **Read-only** (watching): loading a state plays the movie from that
  state's frame and changes nothing. Every player's input comes from the
  movie until it ends; then you have control, still not recording. A state
  from a different timeline than the movie is refused: switch to read+write
  to load it.
- **Switching to read+write during playback** takes over at the current
  frame: the movie is re-recorded from there.
- Frame advance works in both modes.
- **Starting a new match leaves the movie alone** until you load one of the
  project's states, so it can't be overwritten by accident. An empty
  project records from the start.

### Branches

The Branches panel shows the project's save states as a tree. Each state
hangs under the state it was played from, with the number of frames between
them on the line. The tree is worked out from the inputs each state keeps,
so nothing extra is saved.

- **Orange outline**: on the movie (what read-only plays).
- **Filled orange**: the selected state.
- **Click** a state to select it; **double-click** to load it.
- **Right-click** a state to **play the branch to it**: the tool switches
  to read-only, loads an earlier state on that branch (the selected one if
  it's on the way, else the branch's first state) and plays that branch's
  inputs up to the state you clicked. The movie isn't touched. Switching to
  read+write partway through takes over there, and the movie becomes that
  branch.
- **Zoom** with the mouse wheel (around the cursor) or the **−** / **+**
  buttons. **Pan** by dragging empty space. **Fit** (or double-click empty
  space) shows the whole tree again.
- Separate matches (and imported states) start their own trees.

## Command-line controller

`tools\tas.cmd` talks to the tool over a local pipe. With no arguments it's
interactive (Enter steps one frame, `q` quits); with a command it runs that
and exits:

```powershell
tools\tas.cmd step 10
```

| Command | Does |
| --- | --- |
| `pause`, `resume` | Pause or resume |
| `step [n]` | Advance n frames (default 1) |
| `save` | Save a new state |
| `load [n]` | Load state n (1-based), or the selected one |
| `states` | List the project's states |
| `mode [ro\|rw]` | Show or set read-only / read+write |
| `play` | Read-only, then load the selected state |
| `branch <n>` | Play the branch to state n |
| `project` | Show the open project |
| `project save` / `new <path>` / `open <path>` / `saveas <path>` | Manage projects |
| `status` | Paused or running, frame, which frame advance is in use |
| `hitboxes [on\|off]` | Show or hide hitboxes (toggles with no argument) |
| `trace on\|off` | Detailed logging |

It needs the Windows Python launcher (`py`); MSYS/Cygwin Pythons can't open
the pipe.

## Blocking online play without the tool

`build\bin\Rivals2Offline.exe` blocks online play without loading the tool or
changing any files. It patches the game's online connect call in memory and
lasts until the game closes; `--watch` keeps it running for every launch.
`Rivals2TAS.exe` already does this, so you only need it on its own.

## Files

| What | Where |
| --- | --- |
| Projects | `Documents\Rivals 2 TAS\` (by default) |
| Log | `%LOCALAPPDATA%\Rivals2TAS\proxy.log` |
| Panel layout | `%LOCALAPPDATA%\Rivals2TAS\overlay.ini` |
| Older loose save states | `%LOCALAPPDATA%\Rivals2TAS\states\` |

## Troubleshooting

- **Hotkeys do nothing**: Num Lock has to be on and the game window
  focused. Check that `Rivals2TAS.exe` said "Ready" (or look in the log).
- **The overlay doesn't show**: press Num5 with the game in front, and use
  windowed or borderless mode.
- **A panel is off-screen or tiny**: click **Reset layout** in the
  Save states & file panel (or delete `overlay.ini`).
- **Hitboxes stays "(no match)"** during a match: the tool couldn't find
  the game's settings object; the log says "found the game instance" when
  it does.
- **The status line says "Paused (proxy stepping)"**: the game's own frame
  advance wasn't found, so the tool is stepping the netcode itself. It
  still works, but the picture can stutter.
- **"Can't load it"** in read-only: that state is on a different timeline
  than the movie. Switch to read+write (Num4) to load it.
- **Player 2 doesn't respond to their panel**: player 2 must be a human
  player (a joined controller), not a CPU.
- **Online matches won't connect**: that's the online block. Restart the
  game without the tool to play online.

## Status

| Phase | Goal | State |
| --- | --- | --- |
| 1 | Hooks into the netcode + online block | Done |
| 2 | Pause, frame advance, input recording and playback | Done |
| 3 | Save states | Done |
| 4 | TAS editor | Projects, branches, re-record and input panels done; an input piano roll isn't started |

## How it works

Rivals 2 runs even local matches through its rollback netcode library,
SnapNet (`SnapNetCore.dll`). The tool hooks the game's calls into it to
pause and step the frame loop, read and rewrite each player's input, send
the game's own save/load-state messages, and refuse online connections.
[docs/NOTES.md](docs/NOTES.md) has the research behind all of it.

| Folder | Contents |
| --- | --- |
| `proxy\` | The tool itself (hooks, overlay, save states, projects, playback, branches view) |
| `loader\` | `Rivals2TAS.exe` (loads the tool) and `Rivals2Offline.exe` (online block only) |
| `tools\` | `tas.cmd` / `tas.py` (the controller) and reverse-engineering scripts |
| `docs\` | Research notes and images |
