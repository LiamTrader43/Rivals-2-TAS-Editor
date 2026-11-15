// The timeline view: the project's save states as a tree of branches (the
// panel beside the TAS overlay). Drawing only; overlay.cpp owns the window
// and its zoom/pan, and project::StateTree() supplies the tree.
#pragma once

#include <windows.h>

#include <vector>

namespace timeline
{

struct Node
{
    int index;   // state index (shown 1-based)
    int parent;  // state index, or -1
    int frame;
    bool onMovie;
};

struct Hit
{
    int index;
    RECT rect;  // in the painted device's pixels
};

// How the tree is shown: fitted to the panel, or at a zoom with the tree's
// top-left corner `panX`, `panY` pixels from the tree area's top-left.
struct View
{
    bool fit = true;
    float zoom = 1.0f;  // 1 = 100%
    float panX = 0, panY = 0;
};

// What Paint drew, for the window's mouse handling.
struct Info
{
    std::vector<Hit> nodes;
    RECT area{};                    // where the tree is drawn (clipped)
    RECT zoomOut{}, zoomIn{}, fit{};  // header buttons
    float zoom = 1.0f;              // the zoom actually used (fitted or not)
    float originX = 0, originY = 0;  // the tree's top-left corner, in pixels
};

// Starts GDI+ (once, on the thread that paints).
void Startup();

// Paints the whole panel, width x height pixels, at `scale` (DPI).
void Paint(HDC dc, int width, int height, float scale, const std::vector<Node>& nodes, int selected,
           const View& view, Info* info);

// Zoom limits.
constexpr float kMinZoom = 0.2f;
constexpr float kMaxZoom = 3.0f;

}  // namespace timeline
