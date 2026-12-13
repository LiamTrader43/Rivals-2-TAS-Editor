// Customizable hotkeys: which key (plus Ctrl/Shift/Alt) runs each action.
// Kept in %LOCALAPPDATA%\Rivals2TAS\hotkeys.ini; the Settings panel edits
// them. Thread-safe: the hotkey thread reads while the overlay writes.
#pragma once

#include <cstddef>

namespace hotkeys
{

enum Action
{
    kFrameAdvance,   // pause; once paused, one frame per press
    kResume,
    kSaveState,
    kLoadState,
    kPreviousState,
    kNextState,
    kToggleMode,     // read-only <-> read+write
    kToggleOverlay,  // show/hide every panel
    kToggleHitboxes,
    kTogglePianoRoll,
    kActionCount
};

// Modifier bits.
constexpr int kCtrl = 1;
constexpr int kShift = 2;
constexpr int kAlt = 4;

struct Binding
{
    int key = 0;   // virtual-key code; 0 = none
    int mods = 0;  // kCtrl | kShift | kAlt, matched exactly
};

// Reads hotkeys.ini (missing or bad entries keep their defaults).
void Load();

const char* Label(Action action);  // "Save state"
Binding Get(Action action);
// Binds `action`, taking the key away from any other action that had it.
void Set(Action action, Binding binding);
void Clear(Action action);  // refused for kToggleOverlay (the panels need a way back)
void ResetDefaults();

// "Num9", "Ctrl+F5", "(none)".
void Describe(Binding binding, char* out, size_t size);
void DescribeAction(Action action, char* out, size_t size);

// Rebinding: the next key pressed (with its modifiers) becomes the action's
// key; Esc cancels.
void StartCapture(Action action);
int Capturing();  // the action waiting for a key, or -1
void CancelCapture();

// Called by the hotkey thread every few ms. While a capture is running it
// watches the keyboard for it and returns true; hotkeys shouldn't fire then.
bool PollCapture();

// Ctrl/Shift/Alt held right now.
int CurrentModifiers();

// The last thing that changed ("Num1 moved here from Next state"), for the
// Settings panel.
void LastMessage(char* out, size_t size);

}  // namespace hotkeys
