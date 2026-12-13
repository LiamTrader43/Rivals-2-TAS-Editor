// The piano roll. See pianoroll.h.

#define NOMINMAX  // std::min / std::max, not the windows.h macros
#include "pianoroll.h"

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <set>
#include <vector>

#include "inputs.h"
#include "playback.h"
#include "project.h"

namespace pianoroll
{
namespace
{

using namespace inputs;

// The overlay's palette (overlay.cpp).
const COLORREF kBackground = RGB(24, 24, 30);
const COLORREF kRowAlt = RGB(29, 29, 36);
const COLORREF kPastEnd = RGB(17, 17, 21);
const COLORREF kGrid = RGB(44, 44, 54);
const COLORREF kBorder = RGB(80, 80, 92);
const COLORREF kText = RGB(232, 232, 238);
const COLORREF kDim = RGB(150, 150, 162);
const COLORREF kFaint = RGB(96, 96, 108);
const COLORREF kAccent = RGB(255, 140, 40);
const COLORREF kOnAccent = RGB(20, 20, 24);
const COLORREF kControl = RGB(46, 46, 56);
const COLORREF kCurrentRow = RGB(92, 58, 22);
const COLORREF kSelectedRow = RGB(46, 58, 92);
const COLORREF kPad = RGB(34, 34, 42);
const COLORREF kAnchor = RGB(80, 190, 110);  // an automatic save state

constexpr int kPlayersShown = 2;  // the overlay drives players 1 and 2
constexpr int kExtraRows = 600;   // rows past the movie's end, to extend it

// Layout, logical pixels.
constexpr int kToolbarY = 28, kToolbarH = 22;
constexpr int kHeaderY = 54, kHeaderH = 18;
constexpr int kGridY = 74;
constexpr int kRowH = 18;
constexpr int kBottomH = 132;  // the stick pads and messages under the grid
constexpr int kFrameX = 12, kFrameW = 58;
constexpr int kToggleX = kFrameX + kFrameW + 2, kToggleW = 30;
constexpr int kStickX = kToggleX + kToggleCount * kToggleW + 2, kStickW = 70;
constexpr int kRightStickX = kStickX + kStickW + 2, kRightStickW = 62;

struct Box
{
    int x, y, w, h;
    bool Contains(int px, int py) const { return px >= x && px < x + w && py >= y && py < y + h; }
};
constexpr Box kPlayerButton[kPlayersShown] = { { 12, kToolbarY, 40, kToolbarH }, { 56, kToolbarY, 40, kToolbarH } };
constexpr Box kFollowButton{ 100, kToolbarY, 70, kToolbarH };
constexpr Box kGoButton{ 174, kToolbarY, 100, kToolbarH };

// View state (overlay thread only).
int g_player = 0;
int g_top = 0;  // first frame shown
bool g_follow = true;
int g_selA = -1, g_selB = -1;  // selected frames (inclusive, either order)
char g_message[160] = "";

enum class Drag
{
    None,
    Paint,      // painting a toggle column
    LeftPad,    // setting the selected frames' left stick
    RightPad,
};
Drag g_drag = Drag::None;
int g_dragToggle = 0;
bool g_dragValue = false;
int g_dragLast = -1;

// From the last paint, for mouse handling.
float g_unit = 1.0f;
int g_width = 0, g_height = 0;
int g_rows = 0;

int S(int v)
{
    return static_cast<int>(v * g_unit + 0.5f);
}

RECT R(const Box& b)
{
    return { S(b.x), S(b.y), S(b.x + b.w), S(b.y + b.h) };
}

void SetMessage(const char* format, ...)
{
    va_list args;
    va_start(args, format);
    vsnprintf(g_message, sizeof(g_message), format, args);
    va_end(args);
}

void Fill(HDC dc, const RECT& r, COLORREF color)
{
    HBRUSH brush = CreateSolidBrush(color);
    FillRect(dc, &r, brush);
    DeleteObject(brush);
}

void Frame(HDC dc, const RECT& r, COLORREF color)
{
    HBRUSH brush = CreateSolidBrush(color);
    FrameRect(dc, &r, brush);
    DeleteObject(brush);
}

void Text(HDC dc, const char* text, RECT r, COLORREF color, UINT format = DT_LEFT | DT_VCENTER | DT_SINGLELINE)
{
    SetTextColor(dc, color);
    DrawTextA(dc, text, -1, &r, format | DT_NOPREFIX | DT_END_ELLIPSIS);
}

void Button(HDC dc, const Box& box, const char* label, bool on)
{
    RECT r = R(box);
    Fill(dc, r, on ? kAccent : kControl);
    Frame(dc, r, kBorder);
    Text(dc, label, r, on ? kOnAccent : kText, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
}

int GridBottom()
{
    return std::max(kGridY + kRowH, static_cast<int>(g_height / g_unit) - kBottomH);
}

int SelFirst() { return std::min(g_selA, g_selB); }
int SelLast() { return std::max(g_selA, g_selB); }
bool HasSelection() { return g_selA >= 0 && g_selB >= 0; }

// The pads under the grid.
Box LeftPad()
{
    return { 12, GridBottom() + 8, 96, 96 };
}

Box RightPad()
{
    return { 116, GridBottom() + 8 + 32, 64, 64 };
}

// The frame at logical y in the grid, or -1.
int FrameAt(int ly)
{
    if (ly < kGridY || ly >= GridBottom())
        return -1;
    return g_top + (ly - kGridY) / kRowH;
}

int MaxFrame()
{
    return project::MovieFrames() - 1 + kExtraRows;
}

// Edits one frame of the shown player's input with `change`; false (and a
// message) if there's nothing to edit yet.
template <typename Change>
bool EditFrame(int frame, Change change)
{
    uint8_t bytes[32] = {};
    uint64_t bits = 0;
    if (!project::EditableInput(frame, g_player, bytes, sizeof(bytes), &bits))
    {
        SetMessage(project::MovieFrames() == 0 ? "Nothing to edit yet: record some of a match first"
                                               : "Player %d has no input in this movie",
                   g_player + 1);
        return false;
    }
    change(bytes);
    return project::EditMovie(frame, g_player, bytes, bits);
}

void PaintToggle(int frame)
{
    EditFrame(frame, [](uint8_t* bytes) { SetToggle(bytes, g_dragToggle, g_dragValue); });
}

// A pad point -> stick value, snapping to the center and the edges.
int PadValue(int at, int from, int size, bool invert)
{
    int v = static_cast<int>((at - from) * 254.0 / (size - 1) - 127.0 + (at - from < 0 ? -0.5 : 0.5));
    if (invert)
        v = -v;
    v = std::clamp(v, -127, 127);
    if (v > -8 && v < 8)
        v = 0;
    if (v >= 120)
        v = 127;
    if (v <= -120)
        v = -127;
    return v;
}

void SetSticks(bool right, int x, int y)
{
    if (!HasSelection())
    {
        SetMessage("Select some frames first (click a frame number; Shift+click for a range)");
        return;
    }
    playback::BeforeEdit();
    for (int f = SelFirst(); f <= SelLast(); ++f)
    {
        bool ok = EditFrame(f, [&](uint8_t* bytes) {
            if (right)
            {
                PutAxis(bytes, kRightX, x);
                PutAxis(bytes, kRightY, y);
            }
            else
            {
                bool flick = ToggleOn(bytes, kFlickToggle);
                PutLeftStick(bytes, x, y);
                if (flick)
                    SetToggle(bytes, kFlickToggle, true);  // follow the new direction
            }
        });
        if (!ok)
            break;
    }
    SetMessage("%s stick %d, %d on frames %d-%d", right ? "Right" : "Left", x, y, SelFirst(), SelLast());
}

void PadDrag(int lx, int ly)
{
    bool right = g_drag == Drag::RightPad;
    Box pad = right ? RightPad() : LeftPad();
    lx = std::clamp(lx, pad.x, pad.x + pad.w - 1);
    ly = std::clamp(ly, pad.y, pad.y + pad.h - 1);
    SetSticks(right, PadValue(lx, pad.x, pad.w, false), PadValue(ly, pad.y, pad.h, true));
}

// The selected frames' stick (the first selected frame's), for the pads.
bool SelectedSticks(int* lx, int* ly, int* rx, int* ry)
{
    if (!HasSelection())
        return false;
    uint8_t bytes[32] = {};
    uint64_t bits = 0;
    if (!project::EditableInput(SelFirst(), g_player, bytes, sizeof(bytes), &bits))
        return false;
    *lx = GetAxis(bytes, kLeftX);
    *ly = GetAxis(bytes, kLeftY);
    *rx = GetAxis(bytes, kRightX);
    *ry = GetAxis(bytes, kRightY);
    return true;
}

void DrawPad(HDC dc, const Box& box, bool known, int x, int y)
{
    RECT pad = R(box);
    Fill(dc, pad, kPad);
    Frame(dc, pad, kBorder);
    HPEN grid = CreatePen(PS_SOLID, 1, RGB(64, 64, 76));
    HGDIOBJ oldPen = SelectObject(dc, grid);
    MoveToEx(dc, (pad.left + pad.right) / 2, pad.top, nullptr);
    LineTo(dc, (pad.left + pad.right) / 2, pad.bottom);
    MoveToEx(dc, pad.left, (pad.top + pad.bottom) / 2, nullptr);
    LineTo(dc, pad.right, (pad.top + pad.bottom) / 2);
    HGDIOBJ oldBrush = SelectObject(dc, GetStockObject(NULL_BRUSH));
    Ellipse(dc, pad.left + 1, pad.top + 1, pad.right - 1, pad.bottom - 1);
    if (known)
    {
        int px = pad.left + (x + 127) * (pad.right - pad.left - 1) / 254;
        int py = pad.top + (127 - y) * (pad.bottom - pad.top - 1) / 254;
        HPEN line = CreatePen(PS_SOLID, S(2), kAccent);
        SelectObject(dc, line);
        MoveToEx(dc, (pad.left + pad.right) / 2, (pad.top + pad.bottom) / 2, nullptr);
        LineTo(dc, px, py);
        HBRUSH dot = CreateSolidBrush(kAccent);
        SelectObject(dc, dot);
        Ellipse(dc, px - S(4), py - S(4), px + S(4), py + S(4));
        SelectObject(dc, oldPen);
        DeleteObject(line);
        DeleteObject(dot);
    }
    SelectObject(dc, oldBrush);
    SelectObject(dc, oldPen);
    DeleteObject(grid);
}

}  // namespace

void Describe(char* out, size_t size)
{
    int frames = project::MovieFrames();
    int current = project::TimelineFrame();
    if (current >= 0)
        snprintf(out, size, "Player %d  -  frame %d / %d", g_player + 1, current, frames ? frames - 1 : 0);
    else
        snprintf(out, size, "Player %d  -  %d frames", g_player + 1, frames);
}

void Paint(HDC dc, int width, int height, float unit)
{
    g_unit = unit;
    g_width = width;
    g_height = height;
    Fill(dc, { 0, 0, width, height }, kBackground);

    HFONT font = CreateFontW(-S(13), 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0,
                             L"Segoe UI");
    HFONT smallFont = CreateFontW(-S(11), 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0,
                              L"Segoe UI");
    HGDIOBJ oldFont = SelectObject(dc, font);
    SetBkMode(dc, TRANSPARENT);

    int movieFrames = project::MovieFrames();
    int current = project::TimelineFrame();
    int seek = playback::SeekTarget();
    int gridBottom = GridBottom();
    g_rows = std::max(1, (gridBottom - kGridY) / kRowH);
    if (g_follow && current >= 0)
        g_top = std::max(0, current - g_rows / 3);
    g_top = std::clamp(g_top, 0, std::max(0, MaxFrame() - g_rows + 1));

    // Toolbar
    for (int p = 0; p < kPlayersShown; ++p)
    {
        char label[8];
        snprintf(label, sizeof(label), "P%d", p + 1);
        Button(dc, kPlayerButton[p], label, g_player == p);
    }
    Button(dc, kFollowButton, "Follow", g_follow);
    char go[48];
    if (HasSelection())
        snprintf(go, sizeof(go), "Go to %d", SelFirst());
    else
        snprintf(go, sizeof(go), "Go to frame");
    Button(dc, kGoButton, go, false);
    char counts[64];
    snprintf(counts, sizeof(counts), "%d frame%s in the movie", movieFrames, movieFrames == 1 ? "" : "s");
    Text(dc, counts, { S(kGoButton.x + kGoButton.w + 8), S(kToolbarY), width - S(12), S(kToolbarY + kToolbarH) },
         kDim, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);

    // Column headers
    SelectObject(dc, smallFont);
    RECT header{ S(kFrameX), S(kHeaderY), S(kFrameX + kFrameW), S(kHeaderY + kHeaderH) };
    Text(dc, "Frame", header, kDim);
    for (int t = 0; t < kToggleCount; ++t)
    {
        RECT r{ S(kToggleX + t * kToggleW), S(kHeaderY), S(kToggleX + (t + 1) * kToggleW), S(kHeaderY + kHeaderH) };
        Text(dc, t < kActionCount ? kActions[t].shortLabel : "Flk", r, kDim, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    }
    Text(dc, "Stick", { S(kStickX), S(kHeaderY), S(kStickX + kStickW), S(kHeaderY + kHeaderH) }, kDim,
         DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    Text(dc, "R-stick", { S(kRightStickX), S(kHeaderY), S(kRightStickX + kRightStickW), S(kHeaderY + kHeaderH) },
         kDim, DT_CENTER | DT_VCENTER | DT_SINGLELINE);

    // Automatic save states (green) and branches (orange), marked in the
    // frame column.
    std::vector<int> anchorList = project::AnchorFrames(g_top, g_top + g_rows);
    std::set<int> anchors(anchorList.begin(), anchorList.end()), branchFrames;
    for (const project::BranchInfo& branch : project::Branches())
        branchFrames.insert(branch.frame);

    // Rows
    int right = kRightStickX + kRightStickW;
    for (int row = 0; row < g_rows; ++row)
    {
        int frame = g_top + row;
        if (frame > MaxFrame())
            break;
        int y = kGridY + row * kRowH;
        RECT rowRect{ S(kFrameX), S(y), S(right), S(y + kRowH) };
        bool past = frame >= movieFrames;
        bool selected = HasSelection() && frame >= SelFirst() && frame <= SelLast();
        COLORREF back = past ? kPastEnd : frame == current ? kCurrentRow : selected ? kSelectedRow
                                                                                   : (frame / 5) % 2 ? kRowAlt
                                                                                                     : kBackground;
        Fill(dc, rowRect, back);
        if (past && frame == current)
            Fill(dc, rowRect, kCurrentRow);
        if (frame == seek)
            Frame(dc, rowRect, kAccent);

        char number[24];
        snprintf(number, sizeof(number), "%d", frame);
        RECT numberRect{ S(kFrameX + 12), S(y), S(kFrameX + kFrameW - 4), S(y + kRowH) };
        Text(dc, number, numberRect, past ? kFaint : kText, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
        if (anchors.count(frame))
            Fill(dc, { S(kFrameX), S(y + 2), S(kFrameX + 3), S(y + kRowH - 2) }, kAnchor);
        if (branchFrames.count(frame))
        {
            HBRUSH dot = CreateSolidBrush(kAccent);
            HGDIOBJ oldBrush = SelectObject(dc, dot);
            HGDIOBJ oldPen = SelectObject(dc, GetStockObject(NULL_PEN));
            int cy = S(y + kRowH / 2);
            Ellipse(dc, S(kFrameX + 2), cy - S(4), S(kFrameX + 2) + S(8), cy + S(4));
            SelectObject(dc, oldPen);
            SelectObject(dc, oldBrush);
            DeleteObject(dot);
        }

        uint8_t bytes[32] = {};
        uint64_t bits = 0;
        if (past || !project::MovieInput(frame, g_player, bytes, sizeof(bytes), &bits))
            continue;
        for (int t = 0; t < kToggleCount; ++t)
        {
            if (!ToggleOn(bytes, t))
                continue;
            RECT cell{ S(kToggleX + t * kToggleW + 3), S(y + 2), S(kToggleX + (t + 1) * kToggleW - 3),
                       S(y + kRowH - 2) };
            Fill(dc, cell, kAccent);
        }
        auto stickText = [&](int ax, int ay, int x, int w) {
            int vx = GetAxis(bytes, ax), vy = GetAxis(bytes, ay);
            char text[24];
            if (vx == 0 && vy == 0)
                snprintf(text, sizeof(text), "-");
            else
                snprintf(text, sizeof(text), "%d, %d", vx, vy);
            Text(dc, text, { S(x), S(y), S(x + w), S(y + kRowH) }, vx || vy ? kText : kFaint,
                 DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        };
        stickText(kLeftX, kLeftY, kStickX, kStickW);
        stickText(kRightX, kRightY, kRightStickX, kRightStickW);
    }

    // Grid lines
    HPEN gridPen = CreatePen(PS_SOLID, 1, kGrid);
    HGDIOBJ oldPen = SelectObject(dc, gridPen);
    for (int t = 0; t <= kToggleCount; ++t)
    {
        int x = S(kToggleX + t * kToggleW);
        MoveToEx(dc, x, S(kGridY), nullptr);
        LineTo(dc, x, S(kGridY + g_rows * kRowH));
    }
    for (int x : { kStickX, kRightStickX, right })
    {
        MoveToEx(dc, S(x), S(kGridY), nullptr);
        LineTo(dc, S(x), S(kGridY + g_rows * kRowH));
    }
    SelectObject(dc, oldPen);
    DeleteObject(gridPen);
    Frame(dc, { S(kFrameX), S(kGridY), S(right), S(kGridY + g_rows * kRowH) }, kBorder);

    // Stick pads for the selection
    SelectObject(dc, font);
    int lx = 0, ly = 0, rx = 0, ry = 0;
    bool known = SelectedSticks(&lx, &ly, &rx, &ry);
    Box leftPad = LeftPad(), rightPad = RightPad();
    DrawPad(dc, leftPad, known, lx, ly);
    DrawPad(dc, rightPad, known, rx, ry);
    Text(dc, "Right stick", { S(rightPad.x), S(rightPad.y - 22), S(rightPad.x + 90), S(rightPad.y - 4) }, kDim);
    int textX = rightPad.x + rightPad.w + 14;
    char selection[96];
    if (HasSelection())
        snprintf(selection, sizeof(selection), "Frames %d-%d selected (%d)", SelFirst(), SelLast(),
                 SelLast() - SelFirst() + 1);
    else
        snprintf(selection, sizeof(selection), "No frames selected");
    Text(dc, selection, { S(textX), S(leftPad.y), width - S(12), S(leftPad.y + 20) }, kText);
    SelectObject(dc, smallFont);
    const char* hints[] = {
        "Click a cell to flip it; drag down to paint.",
        "Click a frame number to select (Shift: range),",
        "then drag a pad to set those frames' stick.",
        "Double-click a frame number to go to it (green: saved).",
    };
    for (int i = 0; i < 4; ++i)
        Text(dc, hints[i], { S(textX), S(leftPad.y + 22 + i * 16), width - S(12), S(leftPad.y + 38 + i * 16) },
             kDim);
    char status[200];
    if (g_message[0])
        snprintf(status, sizeof(status), "%s", g_message);
    else
        playback::Describe(status, sizeof(status));
    Text(dc, status, { S(textX), S(leftPad.y + 88), width - S(12), S(leftPad.y + 104) }, kAccent);

    SelectObject(dc, oldFont);
    DeleteObject(font);
    DeleteObject(smallFont);
}

bool MouseDown(int x, int y, bool right, bool doubleClick, bool shift)
{
    int lx = static_cast<int>(x / g_unit), ly = static_cast<int>(y / g_unit);
    g_message[0] = '\0';

    // Toolbar
    for (int p = 0; p < kPlayersShown; ++p)
        if (!right && kPlayerButton[p].Contains(lx, ly))
        {
            g_player = p;
            return false;
        }
    if (!right && kFollowButton.Contains(lx, ly))
    {
        g_follow = !g_follow;
        return false;
    }
    if (!right && kGoButton.Contains(lx, ly))
    {
        if (HasSelection())
            playback::SeekTo(SelFirst());
        else
            SetMessage("Select a frame first (click its number)");
        return false;
    }

    // Pads
    Box leftPad = LeftPad(), rightPad = RightPad();
    for (bool isRight : { false, true })
    {
        if (!(isRight ? rightPad : leftPad).Contains(lx, ly))
            continue;
        if (right)
        {
            SetSticks(isRight, 0, 0);
            return false;
        }
        g_drag = isRight ? Drag::RightPad : Drag::LeftPad;
        PadDrag(lx, ly);
        return true;
    }

    // Grid
    int frame = FrameAt(ly);
    if (frame < 0 || frame > MaxFrame())
        return false;
    if (lx >= kFrameX && lx < kToggleX)  // frame number: select / go to
    {
        if (doubleClick && !right)
        {
            g_selA = g_selB = frame;
            playback::SeekTo(frame);
            return false;
        }
        if (shift && g_selA >= 0)
            g_selB = frame;
        else
            g_selA = g_selB = frame;
        g_follow = false;
        return false;
    }
    if (lx >= kToggleX && lx < kStickX)  // a button: flip it, then paint
    {
        int toggle = (lx - kToggleX) / kToggleW;
        if (toggle >= kToggleCount || right)
            return false;
        uint8_t bytes[32] = {};
        uint64_t bits = 0;
        if (!project::EditableInput(frame, g_player, bytes, sizeof(bytes), &bits))
        {
            EditFrame(frame, [](uint8_t*) {});  // sets the message
            return false;
        }
        playback::BeforeEdit();
        g_dragToggle = toggle;
        g_dragValue = !ToggleOn(bytes, toggle);
        if (toggle == kFlickToggle && g_dragValue && GetAxis(bytes, kLeftX) > -120 &&
            GetAxis(bytes, kLeftX) < 120 && GetAxis(bytes, kLeftY) > -120 && GetAxis(bytes, kLeftY) < 120)
            SetMessage("Flick needs the stick at an edge on that frame");
        g_dragLast = frame;
        g_drag = Drag::Paint;
        PaintToggle(frame);
            g_follow = false;
        return true;
    }
    if (lx >= kStickX && lx < kRightStickX + kRightStickW)  // a stick cell
    {
        bool isRight = lx >= kRightStickX;
        if (right)  // right-click: center it (on the selection, if it's in there)
        {
            if (!(HasSelection() && frame >= SelFirst() && frame <= SelLast()))
                g_selA = g_selB = frame;
            SetSticks(isRight, 0, 0);
            return false;
        }
        if (shift && g_selA >= 0)
            g_selB = frame;
        else
            g_selA = g_selB = frame;
        g_follow = false;
        return false;
    }
    return false;
}

void MouseMove(int x, int y)
{
    int lx = static_cast<int>(x / g_unit), ly = static_cast<int>(y / g_unit);
    if (g_drag == Drag::LeftPad || g_drag == Drag::RightPad)
    {
        PadDrag(lx, ly);
        return;
    }
    if (g_drag != Drag::Paint)
        return;
    // Painting: every frame between the last one and the one under the
    // cursor; past the grid's edge, scroll.
    int clampedY = std::clamp(ly, kGridY, GridBottom() - 1);
    if (ly < kGridY && g_top > 0)
        --g_top;
    else if (ly >= GridBottom() && g_top + g_rows <= MaxFrame())
        ++g_top;
    int frame = FrameAt(clampedY);
    if (frame < 0 || frame == g_dragLast)
        return;
    int step = frame > g_dragLast ? 1 : -1;
    for (int f = g_dragLast + step; f != frame + step; f += step)
        PaintToggle(f);
    g_dragLast = frame;
}

void MouseUp()
{
    g_drag = Drag::None;
}

void Wheel(int notches)
{
    g_follow = false;
    g_top = std::max(0, g_top - notches * 3);
}

}  // namespace pianoroll
