<p align="center">
  <img src="docs/banner.png" alt="Rivals 2 TAS Editor" width="100%">
</p>

<p align="center">
  <b>Pause. Step one frame. Set every input. Save, branch, rewind, replay.</b><br>
  A tool-assisted speedrun/superplay (TAS) editor for <b>Rivals of Aether II</b>.
</p>

<p align="center">
  <img alt="Windows 10/11 x64" src="https://img.shields.io/badge/Windows-10%20%7C%2011%20x64-0078D6?style=for-the-badge&logo=windows&logoColor=white">
  <img alt="C++17" src="https://img.shields.io/badge/C%2B%2B-17-00599C?style=for-the-badge&logo=cplusplus&logoColor=white">
  <img alt="CMake" src="https://img.shields.io/badge/build-CMake%20%2B%20MSVC-064F8C?style=for-the-badge&logo=cmake&logoColor=white">
  <img alt="Offline only" src="https://img.shields.io/badge/online%20play-blocked-FF8C28?style=for-the-badge">
</p>

<p align="center">
  <a href="#features">Features</a> ·
  <a href="#getting-started">Getting started</a> ·
  <a href="#your-first-tas">Your first TAS</a> ·
  <a href="#controls">Controls</a> ·
  <a href="#the-overlay">The overlay</a> ·
  <a href="#workflows">Workflows</a> ·
  <a href="#piano-roll">Piano roll</a> ·
  <a href="#projects">Projects</a> ·
  <a href="#troubleshooting">Troubleshooting</a>
</p>

<p align="center">
  <img src="docs/overlay.png" alt="The overlay: Player 1, Project &amp; branches, Branches and the piano roll" width="100%">
</p>

> [!IMPORTANT]
> **Offline only, by design.** While the tool is attached, online matches
> can't connect. It's built for local matches and training mode, so it can't
> be used to cheat online.

<a id="features"></a>

## ✨ Features

|   |   |
| --- | --- |
| ⏯️ **Frame advance** | Uses the game's own smooth single-frame advance. One key press, one frame. |
| 🎮 **Input panels for both players** | Both sticks, every button, and hard-direction flicks. The right stick follows your own right-stick setting (aerials while drifting, and so on). |
| 🔀 **Two workflows** | **Classic** re-recording with save states that branch on their own, or a **piano roll** like BizHawk's TAStudio. Same movie, switch any time. |
| 🎹 **Piano roll** | Every frame's inputs as a grid: flip buttons, paint them over many frames, set sticks, and jump to any frame to see the result. |
| 💾 **Instant save states** | Even while paused. The piano roll also makes one every 10 frames on its own, so going to any frame only replays a few. |
| 🌳 **Branches** | Classic: every save state lands in a zoomable tree. Piano roll: save the movie as a branch whenever you like. |
| 🎞️ **Movies, the Dolphin/BizHawk way** | Record in read+write, watch in read-only, take over at any frame. |
| 📦 **Projects (`.r2m`)** | One file per TAS that saves itself. |
| 🟧 **Hitboxes in any local match** | Training mode's "Show hitboxes", in versus too. |
| 🪟 **ImGui-style panels** | Move, collapse and resize them; your layout is remembered. |
| ⚙️ **Your own hotkeys** | Rebind every action (with Ctrl/Shift/Alt combos) in the Settings panel. |
| 🖥️ **Command-line controller** | Script steps, loads and playback from `tools\tas.cmd`. |

## 📋 Requirements

- **Windows 10 or 11**, 64-bit.
- **Rivals of Aether II** (Steam), in **windowed or borderless** mode.
- A **number pad** with **Num Lock on** for the default hotkeys (or
  [set your own](#settings)).
- **To build it:** Visual Studio with the *Desktop development with C++*
  workload (it includes CMake).
- **For the [command-line controller](#command-line-controller) only:**
  Python 3 with the Windows launcher (`py`).

> [!NOTE]
> The overlay can't draw over exclusive fullscreen. Switch the game to
> windowed or borderless first.

<a id="getting-started"></a>

## 🚀 Getting started

**1. Build it.** Open a **Developer PowerShell for VS** (from the Start
menu), go to this folder, and run:

```powershell
cmake -B build
cmake --build build --config Release
```

You get `Rivals2TAS.exe`, `Rivals2TAS.dll` and `Rivals2Offline.exe` in
`build\bin\`. Prefer an IDE? Open the folder in Visual Studio
(**File > Open > Folder**) and it picks up `CMakeLists.txt` on its own.

> [!TIP]
> If `cmake --version` doesn't end in `-msvc`, a different CMake comes first
> on your PATH (devkitPro's MSYS one, for example) and can't build this. Run
> Visual Studio's own copy with the same arguments:
>
> ```powershell
> & "C:\Program Files\Microsoft Visual Studio\18\Community\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe" -B build
> ```
>
> Adjust the path for your Visual Studio version and edition.

**2. Run `build\bin\Rivals2TAS.exe`.** Any time works: before the game
starts, at a menu, or mid-match. It loads the tool into the running game (or
waits for it to start) and blocks online play. Nothing on disk is changed,
and it lasts until the game closes. `Rivals2TAS.exe --watch` keeps running
and loads the tool into every launch.

**3. Start a local match**, in training mode or local versus.

**4. Press F1** to show the overlay and **Num9** to pause. You're ready! 🎉

> [!WARNING]
> **Antivirus:** because it loads a DLL into another process,
> `Rivals2TAS.exe` can be flagged as a heuristic (Malwarebytes calls it
> `Malware.Heuristic.2518`). Add an exclusion for it. The DLL itself isn't
> flagged.

<a id="your-first-tas"></a>

## 🏁 Your first TAS

New projects start in the **piano roll** workflow; switch in **Settings**
for [classic](#classic) re-recording.

1. With a new project (**New** in the Project & branches panel), start a
   local match. Press **Num9** to pause, **F1** to show the panels and
   **F2** for the piano roll. The movie records from the start of the
   match.
2. **Rough it out:** in the **Player 1** panel, set the stick and buttons
   for the next frame and press **Num9** to advance a frame. Or hide the
   panels (**F1**), press **Num6** and just play. Everything goes into the
   movie, and the tool keeps a save state every 10 frames as you go (the
   green marks in the piano roll).
3. **Refine it in the piano roll:** flip buttons, paint them over frames,
   set sticks. Then **double-click a frame number** to go there: the tool
   loads the save state just before it and replays your edits up to it.
4. **Keep the good ones:** press **Num7** to save the movie as a branch.
   Try something different, and **Num8** (or a double-click in the
   Branches panel) brings the branch back.
5. **Watch it:** switch to **read-only** (**Num4**), double-click frame 0
   and press **Num6**. The movie plays; **Num9** still steps it frame by
   frame.

> [!TIP]
> Going to a frame is quick because there's always a save state close by.
> Use it freely: it's how you check every edit.

<a id="controls"></a>

## ⌨️ Controls

The defaults, with Num Lock on and the game window focused. Every one of
them can be changed in [Settings](#settings).

| Key | Action |
| :---: | --- |
| <kbd>Num9</kbd> | Pause; once paused, advance one frame per press |
| <kbd>Num6</kbd> | Resume |
| <kbd>Num7</kbd> | Classic: save a new state. Piano roll: save the movie as a new branch |
| <kbd>Num8</kbd> | Load the selected state / branch |
| <kbd>Num1</kbd> / <kbd>Num3</kbd> | Select the previous / next state or branch |
| <kbd>Num4</kbd> | Switch between read-only and read+write |
| <kbd>F1</kbd> | Show/hide the overlay (all panels) |
| <kbd>F2</kbd> | Show/hide the piano roll (piano roll workflow) |
| *(none)* | Hitboxes on/off |

<a id="the-overlay"></a>

## 🪟 The overlay

**F1** shows the panels over the game. They're only visible while the
game is in front, and clicking them never takes focus from the game, so the
hotkeys keep working.

<table>
  <tr>
    <td width="50%" valign="top">
      <img src="docs/player.png" alt="The Player 1 panel">
    </td>
    <td width="50%" valign="top">
      <img src="docs/states.png" alt="The Project &amp; branches panel">
    </td>
  </tr>
  <tr>
    <td valign="top">
      <b>Player 1 / Player 2</b><br>
      That player's inputs for the next frames: left and right stick pads,
      the buttons (Jump, Attack, Special, Strong, Shield, Parry, Grab,
      Taunt 1, Taunt 2) and Flick (hard stick directions). The real
      controller's input is shown underneath.
    </td>
    <td valign="top">
      <b>Project &amp; branches</b> (classic: <b>Project &amp; save states</b>)<br>
      <b>Hitboxes</b> on/off, <b>Piano roll</b>, <b>Settings</b>, the
      project (New, Open, Save, Save as), the branches or save states
      (<code>&lt;</code> <code>&gt;</code> to pick, New, Load), the
      read-only/read+write switch, and status messages.
    </td>
  </tr>
</table>

> [!IMPORTANT]
> **While the overlay is shown, both players' inputs come from their
> panels, not their controllers.** Hide it with **F1** to play with the
> controllers again.

- **Sticks:** drag a pad to set it (it snaps to the center and the edges);
  right-click a pad to center it. **Clear all** resets the panel.
- **Right stick:** the game applies your right-stick setting, so the pad
  does whatever your right stick does in game.
- **Player 2** has to be a human player in the match (a joined controller;
  a virtual controller is fine), not a CPU.
- **Hitboxes** turns on training mode's hitbox display in any local match,
  versus included. It shows "(no match)" until a match has started, and
  stays on between matches until you turn it off.

**Move panels around like ImGui windows:**

- **Drag the title bar** to move a panel.
- **Click the arrow** (or double-click the title) to collapse it to just its
  title bar.
- **Drag the bottom-right corner** to resize it. The player and project
  panels zoom with their size; the piano roll and the Branches panel get
  more room.
- Clicking a panel brings it to the front.

Panel positions are remembered between sessions, relative to the game
window. **Reset layout** (in Settings) puts them back to the default.

<a id="piano-roll"></a>

### 🎹 Piano roll

<p align="center">
  <img src="docs/pianoroll.png" alt="The piano roll: one row per frame, a column per button, the sticks, and the stick pads for the selected frames" width="520">
</p>

*Piano roll workflow only.* The movie as a grid, the way NES TAS tools show
it: one row per frame, a
column per button (Jump, Attack, Special, Strong, Shield, Parry, Grab,
Taunt 1, Taunt 2, Flick) and each frame's left and right stick. Open it
with **Piano roll** in the Project & branches panel or <kbd>F2</kbd>.
**P1** / **P2** switches between the players.

- **Flip a button:** click its cell. **Paint:** keep the button held and
  drag down (or up) the column to set it on every frame you pass over.
- **Sticks:** click a frame number to select it (Shift+click for a range),
  then drag the left or right pad under the grid to set those frames'
  stick. Right-click a pad, or a stick cell, to center it.
- **Go to a frame:** double-click its number (or select it and click
  **Go to**). The tool pauses, loads the automatic save state just before
  that frame and replays the few frames up to it, so you land on that frame
  and see exactly what your edits do.
- **Past the end:** the rows after the movie are empty; editing one makes
  the movie longer (the new frames start with nothing pressed).
- The **orange row** is the frame the game is on. **Green marks** are
  automatic save states and **orange dots** are branches. **Follow** keeps
  the current frame in view.

> [!TIP]
> Editing switches to **read-only** if you were recording, so the game
> plays your edits instead of recording over them. If the game is playing
> the movie, an edit to a later frame takes effect when it gets there.

> [!NOTE]
> Flick sets the hard-direction bit for the way the stick points, so it
> needs the stick at an edge on that frame.

<a id="settings"></a>

### ⚙️ Settings

<img src="docs/settings.png" alt="The Settings panel, waiting for a new key" align="right" width="300">

Click **Settings** in the Project & branches panel to open it (click again
to close it).

- **Workflow:** **Classic** or **Piano roll** for the open project (see
  [Workflows](#workflows)).
- **Change a hotkey:** click its key, then press the new one. Hold Ctrl,
  Shift or Alt with it for a combo, like <kbd>Ctrl</kbd>+<kbd>F5</kbd>.
  **Esc** cancels.
- **Clear a hotkey:** right-click it.
- A key can only do one thing: giving it to a new action takes it off the
  old one (the panel says so).
- **Reset hotkeys** goes back to the defaults; **Reset layout**
  puts the panels back where they started.
- Show/hide panels always keeps a key, so the overlay can't be locked away.

Hotkeys are saved as you change them and only fire while the game window
is focused.

<br clear="right">

<a id="workflows"></a>

## 🔀 Workflows

Each project uses one of two workflows. They work on **the same movie** but
never see each other's save states, so you can switch (**Settings** >
**Workflow**) without either one getting in the other's way.

| | Classic | Piano roll |
| --- | --- | --- |
| **The idea** | Re-recording, as in Dolphin or FCEUX: save states and frame advance | Editing the movie as a grid, as in BizHawk's TAStudio |
| **Num7** | A save state; the tree of branches builds itself | A branch, saved on purpose |
| **Num8** | Load a state: in read+write the movie is cut there and re-recorded | Load a branch: it becomes the whole movie |
| **Recording** | Drops the movie's later frames as it goes | Overwrites the frame and keeps the ones after it |
| **Branches panel** | A tree of every save state | A list of saved branches |
| **Piano roll** | Not available | Yes (**F2**), with automatic save states every 10 frames |

- **New projects** start in the piano roll workflow. **Projects from
  earlier versions** open as classic, exactly as they were.
- **Classic to piano roll:** clicking **Piano roll** asks which movie to
  start from:
  - **The current movie**, as it is.
  - **The branch to a save state:** click that state in the Branches tree
    first; its inputs up to that state become the movie.

  <img src="docs/switch.png" alt="Settings asking which movie to start the piano roll from" align="right" width="300">

  Either way the classic save states on the movie also become the piano
  roll's save states, so going to a frame works straight away, and the
  classic states themselves stay as they are. If the movie being replaced
  has work no branch holds, it's kept as a piano roll branch first.

  <br clear="right">
- Each workflow's states only match the movie while it hasn't been
  changed elsewhere: after switching, the other workflow's states from
  before an edit still load, later ones show as off the movie.

<a id="classic"></a>

### 🎞️ Classic: save states and the branch tree

<img src="docs/timeline.png" alt="The Branches panel in the classic workflow: save states as a tree" align="right" width="360">

- **Every save state keeps a copy of the inputs that led to it**, so the
  states form a tree on their own: each one hangs under the state it was
  played from, with the frames between them on the line.
- **Read+write** (recording): loading a state makes its inputs the movie,
  and what you play from there is recorded onto it. The movie's later
  frames are dropped, but other save states keep theirs: load a later
  state again and its whole timeline comes back.
- **Read-only** (watching): loading a state plays the movie from that
  state's frame. A state from a different timeline than the movie is
  refused: switch to read+write to load it. Switching to read+write during
  playback takes over at the current frame.
- **In the tree:** orange outline = on the movie, filled = selected.
  **Click** to select, **double-click** to load, **right-click** to **play
  the branch to that state** (read-only, from an earlier state on it,
  without touching the movie). Zoom with the wheel or **−** / **+**, drag
  to pan, **Fit** to see it all.

<br clear="right">

### 🎹 Piano roll: automatic save states and branches

<img src="docs/branches.png" alt="The Branches panel in the piano roll workflow: a list of saved branches" align="right" width="360">

- **Frame 0 is the first frame of gameplay.** Menus, character select and
  loading aren't counted or recorded, and each game of a set starts again
  at 0. (Projects from earlier versions counted from character select; they
  still load and play fine.)
- **The match follows the movie** once you go to a frame or load a branch
  (or from the start, with an empty movie). While it does, the tool makes
  an automatic save state every 10 frames.
- **Read+write** (recording): what's played is written into the movie at
  the frame the match is on; the frames after it stay. **Read-only**
  (playing): the movie drives every player's input; past its end you have
  control, and read+write there keeps recording onto the end.
- **Editing or re-recording frame F** drops the automatic save states from
  F on; they're remade as the movie plays again.
- **Branches** are saved on purpose: **New branch** (**Num7**) keeps the
  whole movie plus a save state at the current frame. **Load** (**Num8**,
  or a double-click in the list) makes it the movie and jumps to its frame.
  If the movie has changes that aren't in any branch, loading another keeps
  them as a new branch first. **Delete**, then **Sure?**, removes one.

<br clear="right">

<a id="projects"></a>

## 📦 Projects (`.r2m`)

A project file holds one TAS: its movie, its workflow, its save states or
branches, and the mode.

- Use **New**, **Open**, **Save** and **Save as** in the Project & branches
  panel.
- **Projects save themselves:** save states and branches right away,
  everything else every 5 seconds, and before switching projects. In the
  piano roll workflow about one automatic save state a second goes in the
  file; the rest are remade as the movie plays.
- The last project reopens next time. The first one is
  `Documents\Rivals 2 TAS\Untitled.r2m`.
- Opening a project also writes `<name>.r2m.bak`, a copy as it was when
  opened.

> [!NOTE]
> Save states only load in the same game version and match setup they were
> made in, and only **during a match**: they're refused on the menus, in
> character and stage select, while the match is loading, and on the
> results screen.

> [!TIP]
> **Starting a new match leaves the movie alone** until you load a state or
> branch (or go to a frame), so it can't be overwritten by accident. An
> empty project records from the start.

<a id="command-line-controller"></a>

## 🖥️ Command-line controller

`tools\tas.cmd` talks to the tool over a local pipe. With no arguments it's
interactive (Enter steps one frame, `q` quits); with a command it runs that
and exits:

```powershell
tools\tas.cmd step 10
```

<details>
<summary><b>All commands</b></summary>

| Command | Does |
| --- | --- |
| `pause`, `resume` | Pause or resume |
| `step [n]` | Advance n frames (default 1) |
| `save` | A new save state (classic) / branch (piano roll) |
| `load [n]` | Load state / branch n (1-based), or the selected one |
| `states`, `branches` | List them |
| `mode [ro\|rw]` | Show or set read-only / read+write |
| `workflow [classic\|pianoroll [n]]` | Show or set the project's workflow; `pianoroll n` starts from the branch to classic state n |
| `goto <frame>` | Piano roll: go to a movie frame (load the save state before it, replay to it) |
| `play` | Classic: read-only, then load the selected state |
| `branch <n>` | Classic: play the branch to state n |
| `project` | Show the open project |
| `project save` / `new <path>` / `open <path>` / `saveas <path>` | Manage projects |
| `status` | Paused or running, frame, which frame advance is in use |
| `hitboxes [on\|off]` | Show or hide hitboxes (toggles with no argument) |
| `trace on\|off` | Detailed logging |

</details>

> [!NOTE]
> It needs the Windows Python launcher (`py`); MSYS/Cygwin Pythons can't
> open the pipe.

## 🔒 Blocking online play without the tool

`build\bin\Rivals2Offline.exe` blocks online play without loading the tool
or changing any files. It patches the game's online connect call in memory
and lasts until the game closes; `--watch` keeps it running for every
launch. `Rivals2TAS.exe` already does this, so you only need it on its own.

## 📁 Files

| What | Where |
| --- | --- |
| Projects | `Documents\Rivals 2 TAS\` (by default) |
| Log | `%LOCALAPPDATA%\Rivals2TAS\proxy.log` (the session before: `proxy.previous.log`) |
| Panel layout | `%LOCALAPPDATA%\Rivals2TAS\overlay.ini` |
| Hotkeys | `%LOCALAPPDATA%\Rivals2TAS\hotkeys.ini` |

<a id="troubleshooting"></a>

## 🩺 Troubleshooting

<details>
<summary><b>Hotkeys do nothing</b></summary>

The game window has to be focused, and Num Lock on for number-pad keys.
Check the keys in **Settings** (or delete `hotkeys.ini` for the defaults).
Check that
`Rivals2TAS.exe` said "Ready" (or look in the log).
</details>

<details>
<summary><b>The overlay doesn't show</b></summary>

Press F1 with the game in front, and use windowed or borderless mode.
</details>

<details>
<summary><b>A panel is off-screen or tiny</b></summary>

Click **Reset layout** in Settings (or delete
`overlay.ini`).
</details>

<details>
<summary><b>"Save states are off: this game version needs a tool update"</b></summary>

The game has been patched since this version of the tool. Save states and
hitboxes rely on a few fixed places in the game's code, so they switch
themselves off rather than risk a crash; frame advance and the input panels
keep working. The log names the game build it found.
[docs/NOTES.md](docs/NOTES.md#updating-for-a-new-game-patch) lists what to
update.
</details>

<details>
<summary><b>Hitboxes stays "(no match)" during a match</b></summary>

The tool couldn't find the game's settings object. The log says "found the
game instance" when it does. After a game patch, see the entry above.
</details>

<details>
<summary><b>The status line says "Paused (proxy stepping)"</b></summary>

The game's own frame advance wasn't found, so the tool is stepping the
netcode itself. It still works, but the picture can stutter.
</details>

<details>
<summary><b>"The match is still loading" or "Save states only work during a match"</b></summary>

Save states are blocked outside a running match, so a state can't be made
from (or loaded into) a half-loaded stage or a menu. Wait until the match
is going (a fraction of a second after it starts), then try again.
</details>

<details>
<summary><b>"Can't load it" in read-only (classic)</b></summary>

That state is on a different timeline than the movie. Switch to read+write
(Num4) to load it.
</details>

<details>
<summary><b>"Can't go to frame N: no save state at or before it yet"</b></summary>

Automatic save states only exist where the match has followed the movie.
Go to an earlier frame (or load a branch before it) and play or step
forward to make them, then try again.
</details>

<details>
<summary><b>Player 2 doesn't respond to their panel</b></summary>

Player 2 must be a human player (a joined controller), not a CPU.
</details>

<details>
<summary><b>The game crashes</b></summary>

The tool logs where a crash happened, with its call stack, as `CRASH:`
lines at the end of `%LOCALAPPDATA%\Rivals2TAS\proxy.log`. Starting the game
again moves that log to `proxy.previous.log`, so it isn't lost. Send that
file along with what you were doing.
</details>

<details>
<summary><b>Online matches won't connect</b></summary>

That's the online block. Restart the game without the tool to play online.
</details>

## 🗺️ Roadmap

- [x] Hooks into the netcode, plus the online block
- [x] Pause, frame advance, input recording and playback
- [x] Save states
- [x] Projects, re-recording and input panels
- [x] Hitboxes in any local match
- [x] Customizable hotkeys
- [x] Piano roll: edit every frame's inputs and go to any frame
- [x] Piano roll workflow: automatic save states every 10 frames, branches saved on purpose
- [x] Classic workflow kept alongside it
- [ ] Fast-forward while seeking
- [ ] Mark frames where a replay stopped matching (desync detection)

## 🔧 How it works

Rivals 2 runs even local matches through its rollback netcode library,
SnapNet (`SnapNetCore.dll`). The tool hooks the game's calls into it to
pause and step the frame loop, read and rewrite each player's input, send
the game's own save/load-state messages, and refuse online connections.
[docs/NOTES.md](docs/NOTES.md) has the research behind all of it.

| Folder | Contents |
| --- | --- |
| `proxy\` | The tool itself (hooks, overlay, piano roll, branch tree, save states, projects, playback) |
| `loader\` | `Rivals2TAS.exe` (loads the tool) and `Rivals2Offline.exe` (online block only) |
| `tools\` | `tas.cmd` / `tas.py` (the controller), the screenshot renderer, and reverse-engineering scripts |
| `docs\` | Research notes and the README's images |

<details>
<summary><b>Regenerating the screenshots</b></summary>

The images in `docs\` are drawn by the overlay's own painting code, so they
always match the real panels. After changing a panel:

```powershell
cmake --build build --config Release --target tas_screenshots
build\bin\Rivals2Screenshots.exe docs
```

</details>
