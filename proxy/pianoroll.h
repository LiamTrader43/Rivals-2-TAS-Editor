// The piano roll: the movie as a grid, one row per frame, a column per button
// and stick, for one player at a time. Click a cell to flip it, drag down a
// column to paint it over many frames, select frames and set their sticks on
// the pads, double-click a frame number to go to that frame (load the nearest
// save state before it and replay up to it).
//
// Drawing and mouse handling only, on the overlay's thread; overlay.cpp owns
// the panel's window and its title bar.
#pragma once

#include <windows.h>

#include <cstddef>

namespace pianoroll
{

// Paints the panel's content (everything under the title bar) into `dc`,
// width x height pixels; `unit` is pixels per logical pixel.
void Paint(HDC dc, int width, int height, float unit);

// Mouse input, in the panel's client pixels. MouseDown returns true when a
// drag starts (the overlay captures the mouse until MouseUp).
bool MouseDown(int x, int y, bool right, bool doubleClick, bool shift);
void MouseMove(int x, int y);
void MouseUp();
void Wheel(int notches);  // positive: up (earlier frames)

// For the title bar: "Player 1  -  frame 120 / 4231".
void Describe(char* out, size_t size);

// The panel's smallest useful size, logical pixels.
constexpr int kMinWidth = 520;
constexpr int kMinHeight = 320;

}  // namespace pianoroll
