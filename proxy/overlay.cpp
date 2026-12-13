// TAS overlay panels. See overlay.h.
//
// Each panel is a layered, topmost popup that never takes focus
// (WS_EX_NOACTIVATE), so clicking one leaves the game focused and the
// hotkeys keep working. Like an ImGui window, each has a title bar to drag
// it by, an arrow to collapse it and a grip to resize it. They follow the
// game window and hide whenever the game isn't in front. All drawing is
// plain GDI, double-buffered.

#include "overlay.h"

#define NOMINMAX
#include <windows.h>
#include <commdlg.h>
#include <objbase.h>

#include "display.h"
#include "hotkeys.h"
#include "inputs.h"
#include "pianoroll.h"
#include "playback.h"
#include "project.h"
#include "states.h"
#include "timeline.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <string>
#include <vector>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace overlay
{
namespace
{

// The player input layout (inputs.h).
using namespace inputs;

// --------------------------------------------------------------------------
// State shared with the game thread
// --------------------------------------------------------------------------

// One input panel's player: what's set there, and that player's real input
// for the live display.
struct PlayerInput
{
    std::atomic<int> x{ 0 }, y{ 0 };   // left stick, -127..127, right / up = +
    std::atomic<int> rx{ 0 }, ry{ 0 }; // right stick, same ranges
    std::atomic<uint32_t> toggles{ 0 };  // bit i: kActions[i], or kFlickToggle
    SRWLOCK liveLock = SRWLOCK_INIT;
    uint8_t live[32] = {};
    uint64_t liveBits = 0;
    int dragPad = 0;  // 0: not dragging; 1: the left stick's pad; 2: the right stick's
};
PlayerInput g_players[kPlayers];

std::atomic<bool> g_shown{ false };  // every panel (F1)
std::atomic<bool> g_settingsOpen{ false };  // the Settings panel, opened from Project & branches
std::atomic<bool> g_pianoRollOpen{ false };  // the piano roll (its button or hotkey)
bool g_choosingMovie = false;  // Settings: switching a classic project to the piano roll

std::atomic<bool> g_paused{ false };
std::atomic<bool> g_gameAdvance{ false };
std::atomic<int> g_frame{ -1 };

// --------------------------------------------------------------------------
// Panels: player 1's and player 2's inputs, save states & file, branches.
// Each is its own topmost popup with a title bar (drag: move; arrow or
// double-click: collapse) and a resize grip in its bottom-right corner.
// Where they are is kept relative to the game window, in
// %LOCALAPPDATA%\Rivals2TAS\overlay.ini.
// --------------------------------------------------------------------------

enum PanelId
{
    kPlayer1Panel,  // = player index for the input panels
    kPlayer2Panel,
    kStatesPanel,
    kBranchesPanel,
    kSettingsPanel,
    kPianoRollPanel,
    kPanelCount
};

struct Panel
{
    const char* name;  // in overlay.ini
    int baseW, baseH;  // default size, logical pixels, title bar included
    bool zooms;        // resizing zooms the content (a fixed layout); else the content area grows
    HWND window = nullptr;
    int x = 0, y = 0;  // logical pixels from the game window's client top-left
    int w = 0, h = 0;  // logical pixels (expanded)
    bool collapsed = false;
    bool placed = false;  // has a position (saved, or from the default layout)
};
Panel g_panels[kPanelCount] = {
    { "player1", 300, 398, true },
    { "player2", 300, 398, true },
    { "states", 300, 316, true },
    { "branches", 360, 430, false },
    { "settings", 300, 436, true },
    { "pianoroll", 520, 560, false },
};
int g_order[kPanelCount] = { kPlayer1Panel, kPlayer2Panel, kStatesPanel, kBranchesPanel,
                             kSettingsPanel, kPianoRollPanel };  // back to front

// Moving or resizing a panel by its title bar or grip.
struct ChromeDrag
{
    HWND window = nullptr;
    bool resize = false;
    POINT start{};  // cursor, screen pixels
    int x = 0, y = 0, w = 0, h = 0;
};
ChromeDrag g_chrome;

constexpr int kTitleBar = 24;  // logical pixels
constexpr int kGrip = 14;
constexpr float kMinPanelZoom = 0.6f;
constexpr float kMaxPanelZoom = 2.5f;
constexpr int kMinBranchesW = 260, kMinBranchesH = 220;
constexpr int kGap = 8;      // between panels, default layout
constexpr int kMargin = 16;  // from the game window's edge, default layout

int g_timelineTicks = 0;  // Layout() calls, to repaint the busier panels less often
// Classic: the branch tree's view, and dragging it around.
timeline::Info g_timelineInfo;  // from the last paint: node rects, buttons, zoom
timeline::View g_timelineView;  // fit, or zoom + pan
bool g_timelineDragging = false;
POINT g_dragStart{};
float g_dragPanX = 0, g_dragPanY = 0;
// Branches panel
int g_branchTop = 0;          // first row shown
int g_deleteArmed = -1;       // Delete was clicked once for this branch
ULONGLONG g_deleteArmedAt = 0;
HWND g_game = nullptr;
POINT g_origin{};       // the game window's client top-left, screen pixels
float g_scale = 1.0f;   // the game window's DPI scale
float g_unit = 1.0f;    // S(): the scale of the panel being painted or clicked

struct Box
{
    int x, y, w, h;
    bool Contains(int px, int py) const { return px >= x && px < x + w && py >= y && py < y + h; }
};

// Input panel
constexpr Box kPad{ 12, 80, 130, 130 };
constexpr Box kClear{ 156, 214, 132, 22 };
constexpr Box kRightPad{ 12, 244, 84, 84 };

Box ToggleBox(int i)
{
    return { 156 + (i % 2) * 68, 80 + (i / 2) * 26, 64, 22 };
}

// Save states & file panel
constexpr Box kHitboxes{ 12, 50, 136, 22 };
constexpr Box kPianoRoll{ 152, 50, 66, 22 };   // piano roll workflow
constexpr Box kSettings{ 222, 50, 66, 22 };
constexpr Box kSettingsWide{ 152, 50, 136, 22 };  // classic workflow (no piano roll)
constexpr Box kProjectNew{ 12, 102, 66, 22 };
constexpr Box kProjectOpen{ 82, 102, 66, 22 };
constexpr Box kProjectSave{ 152, 102, 66, 22 };
constexpr Box kProjectSaveAs{ 222, 102, 66, 22 };
constexpr Box kStatePrevious{ 12, 172, 28, 22 };
constexpr Box kStateLabel{ 44, 172, 212, 22 };
constexpr Box kStateNext{ 260, 172, 28, 22 };
constexpr Box kStateSave{ 12, 198, 136, 22 };
constexpr Box kStateLoad{ 152, 198, 136, 22 };
constexpr Box kMode{ 12, 224, 276, 22 };

// Settings panel: a row per hotkey, then the reset buttons.
constexpr Box kWorkflowClassic{ 104, 50, 90, 22 };
constexpr Box kWorkflowPianoRoll{ 198, 50, 90, 22 };
// Switching a classic project to the piano roll: which movie to start from.
constexpr Box kChooseCurrent{ 12, 100, 276, 22 };
constexpr Box kChooseBranch{ 12, 126, 276, 22 };
constexpr Box kChooseCancel{ 12, 292, 276, 22 };
constexpr int kHotkeyTop = 100, kHotkeyRow = 26;
Box HotkeyBox(int i)
{
    return { 156, kHotkeyTop + i * kHotkeyRow, 132, 22 };
}
constexpr int kSettingsBottom = kHotkeyTop + hotkeys::kActionCount * kHotkeyRow;
constexpr Box kResetHotkeys{ 12, kSettingsBottom + 24, 136, 22 };
constexpr Box kResetLayout{ 152, kSettingsBottom + 24, 136, 22 };

int S(int v)
{
    return static_cast<int>(v * g_unit + 0.5f);
}

RECT R(const Box& b)
{
    return { S(b.x), S(b.y), S(b.x + b.w), S(b.y + b.h) };
}

int Clamp(int v, int low, int high)
{
    return v < low ? low : v > high ? high : v;
}

int Round(float v)
{
    return static_cast<int>(lroundf(v));
}

Panel& PanelOf(HWND window)
{
    LONG_PTR id = GetWindowLongPtrW(window, GWLP_USERDATA);
    return g_panels[id >= 0 && id < kPanelCount ? id : 0];
}

// How much the panel's content is zoomed (1 for the branches panel, whose
// tree area grows instead).
float Zoom(const Panel& panel)
{
    return panel.zooms ? static_cast<float>(panel.w) / panel.baseW : 1.0f;
}

float Unit(const Panel& panel)
{
    return g_scale * Zoom(panel);
}

const COLORREF kBackground = RGB(24, 24, 30);
const COLORREF kBorder = RGB(80, 80, 92);
const COLORREF kText = RGB(232, 232, 238);
const COLORREF kDim = RGB(150, 150, 162);
const COLORREF kAccent = RGB(255, 140, 40);
const COLORREF kControl = RGB(46, 46, 56);
const COLORREF kOnAccent = RGB(20, 20, 24);
const COLORREF kTitle = RGB(40, 40, 50);
const COLORREF kTitleActive = RGB(60, 60, 76);

bool IsOurWindow(HWND window)
{
    if (!window)
        return false;
    for (const Panel& panel : g_panels)
        if (window == panel.window)
            return true;
    return false;
}

// Redraws every panel (a click in one can change what another shows).
void InvalidateAll()
{
    for (const Panel& panel : g_panels)
        if (panel.window)
            InvalidateRect(panel.window, nullptr, FALSE);
}

// --------------------------------------------------------------------------
// Panel geometry and overlay.ini
// --------------------------------------------------------------------------

std::wstring LayoutPath()
{
    wchar_t base[MAX_PATH] = L"";
    GetEnvironmentVariableW(L"LOCALAPPDATA", base, MAX_PATH);
    std::wstring folder = std::wstring(base) + L"\\Rivals2TAS";
    CreateDirectoryW(folder.c_str(), nullptr);
    return folder + L"\\overlay.ini";
}

void ClampSize(Panel& panel)
{
    if (panel.zooms)
    {
        float zoom = static_cast<float>(panel.w) / panel.baseW;
        zoom = zoom < kMinPanelZoom ? kMinPanelZoom : zoom > kMaxPanelZoom ? kMaxPanelZoom : zoom;
        panel.w = Round(panel.baseW * zoom);
        panel.h = Round(panel.baseH * zoom);
    }
    else
    {
        bool roll = &panel == &g_panels[kPianoRollPanel];
        int minW = roll ? pianoroll::kMinWidth : kMinBranchesW;
        int minH = roll ? pianoroll::kMinHeight : kMinBranchesH;
        if (panel.w < minW)
            panel.w = minW;
        if (panel.h < minH)
            panel.h = minH;
    }
}

void SaveLayout()
{
    FILE* file = nullptr;
    if (_wfopen_s(&file, LayoutPath().c_str(), L"w") != 0 || !file)
        return;
    fprintf(file, "# Rivals 2 TAS overlay panels: name x y width height collapsed\n");
    for (const Panel& panel : g_panels)
        if (panel.placed)
            fprintf(file, "%s %d %d %d %d %d\n", panel.name, panel.x, panel.y, panel.w, panel.h,
                    panel.collapsed ? 1 : 0);
    fclose(file);
}

void LoadLayout()
{
    for (Panel& panel : g_panels)
    {
        panel.w = panel.baseW;
        panel.h = panel.baseH;
    }
    FILE* file = nullptr;
    if (_wfopen_s(&file, LayoutPath().c_str(), L"r") != 0 || !file)
        return;
    char line[256];
    while (fgets(line, sizeof(line), file))
    {
        char name[32];
        int x, y, w, h, collapsed;
        if (sscanf_s(line, "%31s %d %d %d %d %d", name, static_cast<unsigned>(sizeof(name)), &x, &y, &w, &h,
                     &collapsed) != 6)
            continue;
        for (Panel& panel : g_panels)
        {
            if (strcmp(panel.name, name) != 0)
                continue;
            panel.x = x;
            panel.y = y;
            panel.w = w;
            panel.h = h;
            panel.collapsed = collapsed != 0;
            panel.placed = true;
            ClampSize(panel);
        }
    }
    fclose(file);
}

// Panels without a position yet: stacked down from the game window's
// top-left corner, wrapping to a new column when the next one would run
// past its bottom.
void PlaceDefaults(const RECT& client)
{
    int bottom = Round(client.bottom / g_scale) - kMargin;
    int x = kMargin, y = kMargin, columnWidth = 0;
    for (Panel& panel : g_panels)
    {
        if (panel.placed)
            continue;
        if (y != kMargin && y + panel.h > bottom)
        {
            x += columnWidth + kGap;
            y = kMargin;
            columnWidth = 0;
        }
        panel.x = x;
        panel.y = y;
        panel.placed = true;
        y += panel.h + kGap;
        if (panel.w > columnWidth)
            columnWidth = panel.w;
    }
}

// The panel's window rectangle on screen. Its title bar is kept on the
// screen so it can always be dragged back.
RECT PanelRect(const Panel& panel)
{
    int width = Round(panel.w * g_scale);
    int height = panel.collapsed ? Round(kTitleBar * Unit(panel)) : Round(panel.h * g_scale);
    int left = g_origin.x + Round(panel.x * g_scale);
    int top = g_origin.y + Round(panel.y * g_scale);
    int screenX = GetSystemMetrics(SM_XVIRTUALSCREEN), screenY = GetSystemMetrics(SM_YVIRTUALSCREEN);
    int screenW = GetSystemMetrics(SM_CXVIRTUALSCREEN), screenH = GetSystemMetrics(SM_CYVIRTUALSCREEN);
    int keep = Round(48 * g_scale);
    left = Clamp(left, screenX - width + keep, screenX + screenW - keep);
    top = Clamp(top, screenY, screenY + screenH - Round(kTitleBar * Unit(panel)));
    return { left, top, left + width, top + height };
}

// Moves/sizes the panel's window to where the panel says (and shows it).
void Place(const Panel& panel)
{
    if (!panel.window)
        return;
    RECT r = PanelRect(panel);
    SetWindowPos(panel.window, HWND_TOPMOST, r.left, r.top, r.right - r.left, r.bottom - r.top,
                 SWP_NOACTIVATE | SWP_SHOWWINDOW);
}

void BringToFront(const Panel& panel)
{
    int id = static_cast<int>(&panel - g_panels);
    int at = 0;
    while (at < kPanelCount && g_order[at] != id)
        ++at;
    for (; at + 1 < kPanelCount; ++at)
        g_order[at] = g_order[at + 1];
    g_order[kPanelCount - 1] = id;
    SetWindowPos(panel.window, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
}

void ToggleCollapsed(Panel& panel)
{
    panel.collapsed = !panel.collapsed;
    Place(panel);
    InvalidateRect(panel.window, nullptr, FALSE);
    SaveLayout();
}

void ResetLayout()
{
    for (Panel& panel : g_panels)
    {
        panel.w = panel.baseW;
        panel.h = panel.baseH;
        panel.collapsed = false;
        panel.placed = false;  // the next Layout() places them
    }
    SaveLayout();
}

// --------------------------------------------------------------------------
// Drawing
// --------------------------------------------------------------------------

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
    DrawTextA(dc, text, -1, &r, format | DT_NOPREFIX);
}

void Button(HDC dc, const Box& box, const char* label, bool on = false)
{
    RECT r = R(box);
    Fill(dc, r, on ? kAccent : kControl);
    Frame(dc, r, kBorder);
    Text(dc, label, r, on ? kOnAccent : kText, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
}

void FillPolygon(HDC dc, const POINT* points, int count, COLORREF color)
{
    HBRUSH brush = CreateSolidBrush(color);
    HPEN pen = CreatePen(PS_SOLID, 1, color);
    HGDIOBJ oldBrush = SelectObject(dc, brush);
    HGDIOBJ oldPen = SelectObject(dc, pen);
    Polygon(dc, points, count);
    SelectObject(dc, oldPen);
    SelectObject(dc, oldBrush);
    DeleteObject(pen);
    DeleteObject(brush);
}

// The title bar (collapse arrow, title, `right` text at its right end), the
// border and the resize grip, over whatever the panel painted. g_unit must
// be the panel's.
void DrawChrome(HDC dc, int width, int height, const Panel& panel, const char* title, const char* right,
                COLORREF rightColor)
{
    int bar = S(kTitleBar);
    Fill(dc, { 0, 0, width, bar }, g_chrome.window == panel.window ? kTitleActive : kTitle);

    // Arrow: pointing down when expanded, right when collapsed.
    int cx = bar / 2, cy = bar / 2, r = S(5);
    POINT down[3] = { { cx - r, cy - r / 2 }, { cx + r, cy - r / 2 }, { cx, cy + r * 2 / 3 } };
    POINT side[3] = { { cx - r / 2, cy - r }, { cx - r / 2, cy + r }, { cx + r * 2 / 3, cy } };
    FillPolygon(dc, panel.collapsed ? side : down, 3, kText);

    HFONT bold = CreateFontW(-S(14), 0, 0, 0, FW_BOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0,
                             L"Segoe UI");
    HFONT normal = CreateFontW(-S(12), 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0,
                              L"Segoe UI");
    HGDIOBJ oldFont = SelectObject(dc, normal);
    SetBkMode(dc, TRANSPARENT);
    int titleRight = width - S(8);
    if (right && *right)
    {
        SIZE size{};
        GetTextExtentPoint32A(dc, right, static_cast<int>(strlen(right)), &size);
        Text(dc, right, { width - S(8) - size.cx, 0, width - S(8), bar }, rightColor);
        titleRight = width - S(16) - size.cx;
    }
    SelectObject(dc, bold);
    Text(dc, title, { bar, 0, titleRight, bar }, kText, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    SelectObject(dc, oldFont);
    DeleteObject(bold);
    DeleteObject(normal);

    Frame(dc, { 0, 0, width, height }, kBorder);
    if (!panel.collapsed)
    {
        Fill(dc, { 1, bar - 1, width - 1, bar }, kBorder);
        int g = S(kGrip);
        POINT grip[3] = { { width - 1, height - g }, { width - 1, height - 1 }, { width - g, height - 1 } };
        FillPolygon(dc, grip, 3, kBorder);
    }
}

// A stick pad: the circle, crosshair and the stick's position (-127..127, up = +).
void DrawPad(HDC dc, RECT pad, int x, int y)
{
    Fill(dc, pad, RGB(34, 34, 42));
    Frame(dc, pad, kBorder);
    HPEN grid = CreatePen(PS_SOLID, 1, RGB(64, 64, 76));
    HGDIOBJ oldPen = SelectObject(dc, grid);
    MoveToEx(dc, (pad.left + pad.right) / 2, pad.top, nullptr);
    LineTo(dc, (pad.left + pad.right) / 2, pad.bottom);
    MoveToEx(dc, pad.left, (pad.top + pad.bottom) / 2, nullptr);
    LineTo(dc, pad.right, (pad.top + pad.bottom) / 2);
    HGDIOBJ oldBrush = SelectObject(dc, GetStockObject(NULL_BRUSH));
    Ellipse(dc, pad.left + 1, pad.top + 1, pad.right - 1, pad.bottom - 1);
    int px = pad.left + (x + 127) * (pad.right - pad.left - 1) / 254;
    int py = pad.top + (127 - y) * (pad.bottom - pad.top - 1) / 254;
    HPEN line = CreatePen(PS_SOLID, S(2), kAccent);
    SelectObject(dc, line);
    MoveToEx(dc, (pad.left + pad.right) / 2, (pad.top + pad.bottom) / 2, nullptr);
    LineTo(dc, px, py);
    HBRUSH dot = CreateSolidBrush(kAccent);
    SelectObject(dc, dot);
    Ellipse(dc, px - S(5), py - S(5), px + S(5), py + S(5));
    SelectObject(dc, oldBrush);
    SelectObject(dc, oldPen);
    DeleteObject(dot);
    DeleteObject(line);
    DeleteObject(grid);
}

void DescribeLive(PlayerInput& player, char* out, size_t size)
{
    uint8_t live[32];
    uint64_t bits;
    AcquireSRWLockShared(&player.liveLock);
    memcpy(live, player.live, sizeof(live));
    bits = player.liveBits;
    ReleaseSRWLockShared(&player.liveLock);
    if (bits < kActionBitsEnd)
    {
        snprintf(out, size, "Controller: (no input yet)");
        return;
    }
    int n = snprintf(out, size, "Controller: stick %d, %d", GetAxis(live, kLeftX), GetAxis(live, kLeftY));
    int rx = GetAxis(live, kRightX), ry = GetAxis(live, kRightY);
    if (rx <= -8 || rx >= 8 || ry <= -8 || ry >= 8)  // past a resting stick's drift
        n += snprintf(out + n, size - n, ", right stick %d, %d", rx, ry);
    for (int bit = kActionBitsBegin; bit < kActionBitsEnd && n > 0 && static_cast<size_t>(n) < size; ++bit)
    {
        if (!GetBits(live, bit, 1))
            continue;
        const char* name = nullptr;
        for (const Action& action : kActions)
            if (action.bit == bit)
                name = action.label;
        if (bit == kBitRightHard) name = "Flick right";
        if (bit == kBitLeftHard) name = "Flick left";
        if (bit == kBitDownHard) name = "Flick down";
        if (bit == kBitUpHard) name = "Flick up";
        n += name ? snprintf(out + n, size - n, ", %s", name) : snprintf(out + n, size - n, ", bit %d", bit);
    }
}

void StatusLine(char* out, size_t size)
{
    int frame = g_frame;
    if (frame < 0)
        snprintf(out, size, "No match running");
    else if (g_paused)
        snprintf(out, size, "Paused%s  -  frame %d", g_gameAdvance ? "" : " (proxy stepping)", frame);
    else
        snprintf(out, size, "Running  -  frame %d", frame);
}

// Double-buffered painting of a fixed-layout panel: `draw` paints the
// content (below the status line) into a memory DC with the normal font
// selected; the title bar goes on top. A collapsed panel is just its title
// bar.
template <typename Draw>
void PaintPanel(HWND window, const char* title, const char* right, COLORREF rightColor, Draw draw)
{
    Panel& panel = PanelOf(window);
    g_unit = Unit(panel);
    PAINTSTRUCT ps;
    HDC screen = BeginPaint(window, &ps);
    RECT client;
    GetClientRect(window, &client);
    int width = client.right, height = client.bottom;
    HDC dc = CreateCompatibleDC(screen);
    HBITMAP bitmap = CreateCompatibleBitmap(screen, width, height);
    HGDIOBJ oldBitmap = SelectObject(dc, bitmap);
    HFONT font = CreateFontW(-S(14), 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0,
                             L"Segoe UI");
    HGDIOBJ oldFont = SelectObject(dc, font);
    SetBkMode(dc, TRANSPARENT);

    Fill(dc, { 0, 0, width, height }, kBackground);
    if (!panel.collapsed)
    {
        char status[96];
        StatusLine(status, sizeof(status));
        Text(dc, status, { S(12), S(26), S(288), S(46) }, g_paused ? kAccent : kDim);
        draw(dc);
    }
    DrawChrome(dc, width, height, panel, title, right, rightColor);

    BitBlt(screen, 0, 0, width, height, dc, 0, 0, SRCCOPY);
    SelectObject(dc, oldFont);
    SelectObject(dc, oldBitmap);
    DeleteObject(font);
    DeleteObject(bitmap);
    DeleteDC(dc);
    EndPaint(window, &ps);
}

// --------------------------------------------------------------------------
// What every panel's window does the same way: never take focus, the
// layout timer, the title bar and the resize grip. True if it handled the
// message (`*result` is the answer).
// --------------------------------------------------------------------------

void Layout();
void TogglePianoRollPanel();
bool Classic();  // the open project's workflow

bool CommonMessage(HWND window, UINT message, WPARAM, LPARAM lParam, LRESULT* result)
{
    Panel& panel = PanelOf(window);
    g_unit = Unit(panel);
    *result = 0;
    RECT client;
    GetClientRect(window, &client);
    auto inGrip = [&](POINT p) {
        return !panel.collapsed && p.x >= client.right - S(kGrip) && p.y >= client.bottom - S(kGrip);
    };
    switch (message)
    {
    case WM_MOUSEACTIVATE:
        *result = MA_NOACTIVATE;  // never take focus from the game
        return true;
    case WM_ERASEBKGND:
        *result = 1;
        return true;
    case WM_TIMER:
        Layout();  // the timer lives on player 1's panel
        return true;
    case WM_SETCURSOR:
    {
        POINT p;
        GetCursorPos(&p);
        ScreenToClient(window, &p);
        if ((g_chrome.window == window && g_chrome.resize) || (LOWORD(lParam) == HTCLIENT && inGrip(p)))
        {
            SetCursor(LoadCursorW(nullptr, MAKEINTRESOURCEW(32642)));  // IDC_SIZENWSE
            *result = TRUE;
            return true;
        }
        return false;
    }
    case WM_LBUTTONDOWN:
    case WM_LBUTTONDBLCLK:
    case WM_RBUTTONDOWN:
    {
        POINT p{ static_cast<short>(LOWORD(lParam)), static_cast<short>(HIWORD(lParam)) };
        bool inTitle = p.y < S(kTitleBar);
        BringToFront(panel);
        if (message == WM_RBUTTONDOWN)
            return inTitle;
        if (inTitle && (message == WM_LBUTTONDBLCLK || p.x < S(kTitleBar)))
        {
            ToggleCollapsed(panel);  // the arrow, or a double-click on the title
            return true;
        }
        if (!inTitle && !inGrip(p))
            return false;
        g_chrome.window = window;
        g_chrome.resize = !inTitle;
        GetCursorPos(&g_chrome.start);
        g_chrome.x = panel.x;
        g_chrome.y = panel.y;
        g_chrome.w = panel.w;
        g_chrome.h = panel.h;
        SetCapture(window);
        InvalidateRect(window, nullptr, FALSE);
        return true;
    }
    case WM_MOUSEMOVE:
    {
        if (g_chrome.window != window)
            return false;
        POINT now;
        GetCursorPos(&now);
        float dx = (now.x - g_chrome.start.x) / g_scale, dy = (now.y - g_chrome.start.y) / g_scale;
        if (g_chrome.resize)
        {
            if (panel.zooms)
            {
                // Keeps its shape: the corner's movement along the diagonal.
                float zoom = (g_chrome.w + dx + g_chrome.h + dy) / static_cast<float>(panel.baseW + panel.baseH);
                panel.w = Round(panel.baseW * zoom);
            }
            else
            {
                panel.w = g_chrome.w + Round(dx);
                panel.h = g_chrome.h + Round(dy);
            }
            ClampSize(panel);
        }
        else
        {
            panel.x = g_chrome.x + Round(dx);
            panel.y = g_chrome.y + Round(dy);
        }
        Place(panel);
        InvalidateRect(window, nullptr, FALSE);
        return true;
    }
    case WM_LBUTTONUP:
        if (g_chrome.window != window)
            return false;
        g_chrome.window = nullptr;
        ReleaseCapture();
        InvalidateRect(window, nullptr, FALSE);
        SaveLayout();
        return true;
    case WM_CAPTURECHANGED:
        if (g_chrome.window == window && reinterpret_cast<HWND>(lParam) != window)
        {
            g_chrome.window = nullptr;
            InvalidateRect(window, nullptr, FALSE);
            SaveLayout();
        }
        return false;
    }
    return false;
}

// --------------------------------------------------------------------------
// Input panels (player 1 and player 2)
// --------------------------------------------------------------------------

void PaintInput(HWND window, int index)
{
    PlayerInput& player = g_players[index];
    char title[32];
    snprintf(title, sizeof(title), "Player %d", index + 1);
    PaintPanel(window, title, nullptr, kDim, [&](HDC dc) {
        Text(dc, "These inputs replace this player's controller", { S(12), S(50), S(288), S(70) }, kDim);

        // Stick pads
        int x = player.x, y = player.y;
        DrawPad(dc, R(kPad), x, y);
        char stick[64];
        snprintf(stick, sizeof(stick), "Stick  X %d   Y %d", x, y);
        Text(dc, stick, { S(12), S(214), S(150), S(236) }, kText);

        int rx = player.rx, ry = player.ry;
        DrawPad(dc, R(kRightPad), rx, ry);
        int textLeft = kRightPad.x + kRightPad.w + 10;
        Text(dc, "Right stick", { S(textLeft), S(kRightPad.y), S(288), S(kRightPad.y + 20) }, kText);
        snprintf(stick, sizeof(stick), "X %d   Y %d", rx, ry);
        Text(dc, stick, { S(textLeft), S(kRightPad.y + 20), S(288), S(kRightPad.y + 40) }, kText);
        Text(dc, "Uses your right-stick setting",
             { S(textLeft), S(kRightPad.y + 42), S(288), S(kRightPad.y + kRightPad.h + 4) }, kDim,
             DT_LEFT | DT_WORDBREAK);

        // Toggles
        uint32_t toggles = player.toggles;
        for (int i = 0; i < kToggleCount; ++i)
        {
            Box box = ToggleBox(i);
            Button(dc, box, i == kFlickToggle ? "Flick" : kActions[i].label, (toggles >> i) & 1);
        }
        Button(dc, kClear, "Clear all");

        // Live controller input
        char live[256];
        DescribeLive(player, live, sizeof(live));
        Text(dc, live, { S(12), S(334), S(288), S(370) }, kDim, DT_LEFT | DT_WORDBREAK);

        Text(dc, "Right-click a pad to center it", { S(12), S(372), S(288), S(392) }, kDim);
    });
}

void SetStickFromPoint(PlayerInput& player, int pad, int lx, int ly)
{
    const Box& box = pad == 2 ? kRightPad : kPad;
    int x = (lx - box.x) * 254 / box.w - 127;
    int y = 127 - (ly - box.y) * 254 / box.h;
    auto snap = [](int v) {
        if (v > 127) v = 127;
        if (v < -127) v = -127;
        if (v > -10 && v < 10) v = 0;  // easy to hit center
        if (v > 117) v = 127;          // and the edges
        if (v < -117) v = -127;
        return v;
    };
    (pad == 2 ? player.rx : player.x) = snap(x);
    (pad == 2 ? player.ry : player.y) = snap(y);
}

LRESULT CALLBACK InputProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam)
{
    LRESULT result;
    if (CommonMessage(window, message, wParam, lParam, &result))
        return result;
    int lx = static_cast<int>(static_cast<short>(LOWORD(lParam)) / g_unit);
    int ly = static_cast<int>(static_cast<short>(HIWORD(lParam)) / g_unit);
    int index = static_cast<int>(&PanelOf(window) - g_panels);
    if (index < 0 || index >= kPlayers)
        return DefWindowProcW(window, message, wParam, lParam);
    PlayerInput& player = g_players[index];
    switch (message)
    {
    case WM_PAINT:
        PaintInput(window, index);
        return 0;
    case WM_LBUTTONDOWN:
    case WM_LBUTTONDBLCLK:  // quick second click: a click like any other
        if (kPad.Contains(lx, ly) || kRightPad.Contains(lx, ly))
        {
            player.dragPad = kPad.Contains(lx, ly) ? 1 : 2;
            SetCapture(window);
            SetStickFromPoint(player, player.dragPad, lx, ly);
        }
        else if (kClear.Contains(lx, ly))
        {
            player.toggles = 0;
            player.x = 0;
            player.y = 0;
            player.rx = 0;
            player.ry = 0;
        }
        else
        {
            for (int i = 0; i < kToggleCount; ++i)
                if (ToggleBox(i).Contains(lx, ly))
                    player.toggles ^= 1u << i;
        }
        InvalidateRect(window, nullptr, FALSE);
        return 0;
    case WM_MOUSEMOVE:
        if (player.dragPad)
        {
            SetStickFromPoint(player, player.dragPad, lx, ly);
            InvalidateRect(window, nullptr, FALSE);
        }
        return 0;
    case WM_LBUTTONUP:
        if (player.dragPad)
        {
            player.dragPad = 0;
            ReleaseCapture();
        }
        return 0;
    case WM_RBUTTONDOWN:
        if (kPad.Contains(lx, ly))
        {
            player.x = 0;
            player.y = 0;
        }
        else if (kRightPad.Contains(lx, ly))
        {
            player.rx = 0;
            player.ry = 0;
        }
        InvalidateRect(window, nullptr, FALSE);
        return 0;
    }
    return DefWindowProcW(window, message, wParam, lParam);
}

// --------------------------------------------------------------------------
// Project & branches panel: the project, its branches, the movie mode.
// --------------------------------------------------------------------------

// "New (Num7)", or just "New" when the action has no key.
void WithKey(char* out, size_t size, const char* text, hotkeys::Action action)
{
    hotkeys::Binding binding = hotkeys::Get(action);
    if (!binding.key)
    {
        snprintf(out, size, "%s", text);
        return;
    }
    char key[48];
    hotkeys::Describe(binding, key, sizeof(key));
    snprintf(out, size, "%s (%s)", text, key);
}

void PaintStates(HWND window)
{
    bool classic = Classic();
    PaintPanel(window, classic ? "Project & save states" : "Project & branches", nullptr, kDim, [&](HDC dc) {
        // Training mode's "Show hitboxes", in any local match.
        int hitboxes = display::Hitboxes();
        Button(dc, kHitboxes, hitboxes < 0 ? "Hitboxes (no match)" : hitboxes ? "Hitboxes: on" : "Hitboxes: off",
               hitboxes == 1);
        if (classic)
            Button(dc, kSettingsWide, "Settings", g_settingsOpen);
        else
        {
            Button(dc, kPianoRoll, "Piano roll", g_pianoRollOpen);
            Button(dc, kSettings, "Settings", g_settingsOpen);
        }

        // Project
        char project[200];
        project::Describe(project, sizeof(project));
        Text(dc, project, { S(12), S(80), S(288), S(100) }, kText,
             DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        Button(dc, kProjectNew, "New");
        Button(dc, kProjectOpen, "Open");
        Button(dc, kProjectSave, "Save");
        Button(dc, kProjectSaveAs, "Save as");
        char projectMessage[200];
        project::Message(projectMessage, sizeof(projectMessage));
        Text(dc, projectMessage, { S(12), S(128), S(288), S(146) }, kDim,
             DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);

        // Save states (the project's)
        Text(dc, classic ? "Save states" : "Branches", { S(12), S(150), S(288), S(170) }, kText);
        Button(dc, kStatePrevious, "<");
        Button(dc, kStateNext, ">");
        char label[96];
        WithKey(label, sizeof(label), classic ? "New" : "New branch", hotkeys::kSaveState);
        Button(dc, kStateSave, label);
        WithKey(label, sizeof(label), "Load", hotkeys::kLoadState);
        Button(dc, kStateLoad, label);
        char stateLabel[128];
        if (!states::Label(states::Selected(), stateLabel, sizeof(stateLabel)))
            strcpy_s(stateLabel, classic ? "No save states yet" : "No branches yet");
        RECT labelRect = R(kStateLabel);
        Frame(dc, labelRect, kBorder);
        Text(dc, stateLabel, labelRect, kText, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        // Movie mode: read-only plays the movie from a loaded state; read+write
        // records it.
        bool readOnly = project::ReadOnly();
        WithKey(label, sizeof(label),
                classic    ? (readOnly ? "Read-only: loading plays the movie" : "Read+write: loading re-records")
                : readOnly ? "Read-only: plays the movie"
                           : "Read+write: records into the movie",
                hotkeys::kToggleMode);
        Button(dc, kMode, label, readOnly);

        char message[160];
        states::LastMessage(message, sizeof(message));
        Text(dc, message, { S(12), S(250), S(288), S(268) }, kDim,
             DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        char playbackText[160];
        playback::Describe(playbackText, sizeof(playbackText));
        Text(dc, playbackText, { S(12), S(268), S(288), S(286) }, playback::Active() ? kAccent : kDim,
             DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        char key[48];
        hotkeys::DescribeAction(hotkeys::kToggleOverlay, key, sizeof(key));
        snprintf(label, sizeof(label), "%s: show/hide all panels", key);
        Text(dc, label, { S(12), S(290), S(288), S(310) }, kDim);
    });
}

// --------------------------------------------------------------------------
// Project file dialogs (modal on the overlay's thread; the game keeps running)
// --------------------------------------------------------------------------

// Asks where to create or save a project. Empty if cancelled.
std::wstring AskSavePath(const wchar_t* title)
{
    wchar_t file[MAX_PATH] = L"";
    std::wstring folder = project::Folder();
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = g_panels[kStatesPanel].window;
    ofn.lpstrFilter = L"TAS project (*.r2m)\0*.r2m\0";
    ofn.lpstrFile = file;
    ofn.nMaxFile = MAX_PATH;
    ofn.lpstrInitialDir = folder.c_str();
    ofn.lpstrTitle = title;
    ofn.lpstrDefExt = L"r2m";
    ofn.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR | OFN_EXPLORER;
    return GetSaveFileNameW(&ofn) ? file : L"";
}

// Asks for a project to open, or .r2state files to add to this one.
std::vector<std::wstring> AskOpenPaths()
{
    std::vector<wchar_t> buffer(32768, L'\0');
    std::wstring folder = project::Folder();
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = g_panels[kStatesPanel].window;
    ofn.lpstrFilter = L"TAS project (*.r2m)\0*.r2m\0";
    ofn.lpstrFile = buffer.data();
    ofn.nMaxFile = static_cast<DWORD>(buffer.size());
    ofn.lpstrInitialDir = folder.c_str();
    ofn.lpstrTitle = L"Open TAS project";
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_NOCHANGEDIR | OFN_EXPLORER;
    std::vector<std::wstring> paths;
    if (!GetOpenFileNameW(&ofn))
        return paths;
    // One file: its full path. Several: the folder, then each name.
    std::wstring first = buffer.data();
    const wchar_t* next = buffer.data() + first.size() + 1;
    if (!*next)
        paths.push_back(first);
    for (; *next; next += wcslen(next) + 1)
        paths.push_back(first + L"\\" + next);
    return paths;
}

bool EndsWith(const std::wstring& text, const wchar_t* suffix)
{
    size_t n = wcslen(suffix);
    return text.size() >= n && _wcsicmp(text.c_str() + text.size() - n, suffix) == 0;
}

void OpenFromDialog()
{
    std::vector<std::wstring> paths = AskOpenPaths();
    if (paths.size() == 1 && EndsWith(paths[0], L".r2m"))
        project::Open(paths[0]);
}

LRESULT CALLBACK StatesProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam)
{
    LRESULT result;
    if (CommonMessage(window, message, wParam, lParam, &result))
        return result;
    int lx = static_cast<int>(static_cast<short>(LOWORD(lParam)) / g_unit);
    int ly = static_cast<int>(static_cast<short>(HIWORD(lParam)) / g_unit);
    switch (message)
    {
    case WM_PAINT:
        PaintStates(window);
        return 0;
    case WM_LBUTTONDOWN:
    case WM_LBUTTONDBLCLK:  // quick second click: a click like any other
        if (kHitboxes.Contains(lx, ly))
            display::SetHitboxes(display::Hitboxes() != 1);
        else if (!Classic() && kPianoRoll.Contains(lx, ly))
            TogglePianoRollPanel();
        else if (Classic() ? kSettingsWide.Contains(lx, ly) : kSettings.Contains(lx, ly))
        {
            g_settingsOpen = !g_settingsOpen;
            g_choosingMovie = false;
            if (!g_settingsOpen)
                hotkeys::CancelCapture();
            else if (g_panels[kSettingsPanel].window)
                BringToFront(g_panels[kSettingsPanel]);
        }
        else if (kProjectNew.Contains(lx, ly))
        {
            std::wstring path = AskSavePath(L"New TAS project");
            if (!path.empty())
                project::New(path);
        }
        else if (kProjectOpen.Contains(lx, ly))
            OpenFromDialog();
        else if (kProjectSave.Contains(lx, ly))
            project::SaveNow();
        else if (kProjectSaveAs.Contains(lx, ly))
        {
            std::wstring path = AskSavePath(L"Save TAS project as");
            if (!path.empty())
                project::SaveAs(path);
        }
        else if (kStatePrevious.Contains(lx, ly))
            states::SelectRelative(-1);
        else if (kStateNext.Contains(lx, ly))
            states::SelectRelative(1);
        else if (kStateSave.Contains(lx, ly))
            states::RequestSave();
        else if (kStateLoad.Contains(lx, ly))
            states::RequestLoad(-1);
        else if (kMode.Contains(lx, ly))
            playback::ToggleMode();
        InvalidateAll();
        return 0;
    }
    return DefWindowProcW(window, message, wParam, lParam);
}

// --------------------------------------------------------------------------
// Piano roll panel: the movie as a grid (pianoroll.cpp draws it and handles
// its clicks).
// --------------------------------------------------------------------------

void TogglePianoRollPanel()
{
    g_pianoRollOpen = !g_pianoRollOpen;
    if (g_pianoRollOpen && g_panels[kPianoRollPanel].window)
        BringToFront(g_panels[kPianoRollPanel]);
}

void PaintPianoRoll(HWND window)
{
    Panel& panel = PanelOf(window);
    g_unit = Unit(panel);
    PAINTSTRUCT ps;
    HDC screen = BeginPaint(window, &ps);
    RECT client;
    GetClientRect(window, &client);
    int width = client.right, height = client.bottom;
    HDC dc = CreateCompatibleDC(screen);
    HBITMAP bitmap = CreateCompatibleBitmap(screen, width, height);
    HGDIOBJ oldBitmap = SelectObject(dc, bitmap);
    if (panel.collapsed)
        Fill(dc, { 0, 0, width, height }, kBackground);
    else
        pianoroll::Paint(dc, width, height, g_scale);
    char right[96];
    pianoroll::Describe(right, sizeof(right));
    DrawChrome(dc, width, height, panel, "Piano roll", right, kDim);
    BitBlt(screen, 0, 0, width, height, dc, 0, 0, SRCCOPY);
    SelectObject(dc, oldBitmap);
    DeleteObject(bitmap);
    DeleteDC(dc);
    EndPaint(window, &ps);
}

LRESULT CALLBACK PianoRollProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam)
{
    LRESULT result;
    if (CommonMessage(window, message, wParam, lParam, &result))
        return result;
    int x = static_cast<short>(LOWORD(lParam)), y = static_cast<short>(HIWORD(lParam));
    switch (message)
    {
    case WM_PAINT:
        PaintPianoRoll(window);
        return 0;
    case WM_LBUTTONDOWN:
    case WM_LBUTTONDBLCLK:
    case WM_RBUTTONDOWN:
    {
        // The panel never has focus, so ask the keyboard directly.
        bool shift = (GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0;
        if (pianoroll::MouseDown(x, y, message == WM_RBUTTONDOWN, message == WM_LBUTTONDBLCLK, shift))
            SetCapture(window);
        InvalidateAll();
        return 0;
    }
    case WM_MOUSEMOVE:
        if (GetCapture() == window)
        {
            pianoroll::MouseMove(x, y);
            InvalidateRect(window, nullptr, FALSE);
        }
        return 0;
    case WM_LBUTTONUP:
        pianoroll::MouseUp();
        if (GetCapture() == window)
            ReleaseCapture();
        InvalidateAll();
        return 0;
    case WM_CAPTURECHANGED:
        pianoroll::MouseUp();
        return 0;
    case WM_MOUSEWHEEL:
        pianoroll::Wheel(GET_WHEEL_DELTA_WPARAM(wParam) / WHEEL_DELTA);
        InvalidateRect(window, nullptr, FALSE);
        return 0;
    }
    return DefWindowProcW(window, message, wParam, lParam);
}

// --------------------------------------------------------------------------
// Settings panel: the hotkeys (click one, then press the new key) and the
// layout reset.
// --------------------------------------------------------------------------

void PaintSettings(HWND window)
{
    PaintPanel(window, "Settings", nullptr, kDim, [&](HDC dc) {
        // The project's workflow.
        bool classic = Classic();
        Text(dc, "Workflow", { S(12), S(50), S(100), S(72) }, kText);
        Button(dc, kWorkflowClassic, "Classic", classic && !g_choosingMovie);
        Button(dc, kWorkflowPianoRoll, "Piano roll", !classic || g_choosingMovie);
        if (classic && g_choosingMovie)
        {
            // Which movie the piano roll starts from.
            Text(dc, "Start the piano roll from:", { S(12), S(76), S(288), S(96) }, kText);
            char label[96];
            snprintf(label, sizeof(label), "The current movie (%d frames)", project::MovieFrames());
            Button(dc, kChooseCurrent, label);
            int state = project::SelectedState();
            if (state >= 0)
                snprintf(label, sizeof(label), "The branch to state %d (frame %d)", state + 1,
                         project::StateFrame(state));
            else
                snprintf(label, sizeof(label), "A branch: pick a state in the tree");
            Button(dc, kChooseBranch, label, state >= 0);
            Text(dc,
                 "To use another branch, click the state it leads to in the Branches tree; its inputs up to that "
                 "state become the movie. Your classic save states stay as they are, and the ones on the movie "
                 "also become the piano roll's save states.",
                 { S(12), S(152), S(288), S(288) }, kDim, DT_LEFT | DT_WORDBREAK);
            Button(dc, kChooseCancel, "Cancel");
            return;
        }
        g_choosingMovie = false;
        Text(dc, "Hotkeys", { S(12), S(76), S(150), S(96) }, kText);
        Text(dc, "click to change", { S(156), S(76), S(288), S(96) }, kDim, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
        int capturing = hotkeys::Capturing();
        for (int i = 0; i < hotkeys::kActionCount; ++i)
        {
            auto action = static_cast<hotkeys::Action>(i);
            Box box = HotkeyBox(i);
            Text(dc, hotkeys::Label(action), { S(12), S(box.y), S(box.x - 4), S(box.y + box.h) }, kText,
                 DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
            char key[48];
            if (capturing == i)
                snprintf(key, sizeof(key), "Press a key...");
            else
                hotkeys::DescribeAction(action, key, sizeof(key));
            Button(dc, box, key, capturing == i);
        }
        Text(dc, "Right-click a key to clear it. Esc cancels.",
             { S(12), S(kSettingsBottom), S(288), S(kSettingsBottom + 20) }, kDim);
        Button(dc, kResetHotkeys, "Reset hotkeys");
        Button(dc, kResetLayout, "Reset layout");
        char message[160];
        hotkeys::LastMessage(message, sizeof(message));
        Text(dc, message, { S(12), S(kResetLayout.y + 26), S(288), S(kResetLayout.y + 46) }, kDim,
             DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    });
}

LRESULT CALLBACK SettingsProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam)
{
    LRESULT result;
    if (CommonMessage(window, message, wParam, lParam, &result))
        return result;
    int lx = static_cast<int>(static_cast<short>(LOWORD(lParam)) / g_unit);
    int ly = static_cast<int>(static_cast<short>(HIWORD(lParam)) / g_unit);
    switch (message)
    {
    case WM_PAINT:
        PaintSettings(window);
        return 0;
    case WM_LBUTTONDOWN:
    case WM_LBUTTONDBLCLK:
    case WM_RBUTTONDOWN:
    {
        bool right = message == WM_RBUTTONDOWN;
        bool handled = false;
        if (g_choosingMovie && !right)
        {
            if (kWorkflowClassic.Contains(lx, ly) || kChooseCancel.Contains(lx, ly))
                g_choosingMovie = false;
            else if (kChooseCurrent.Contains(lx, ly) || kChooseBranch.Contains(lx, ly))
            {
                int state = kChooseBranch.Contains(lx, ly) ? project::SelectedState() : -1;
                const char* error = nullptr;
                if (!kChooseBranch.Contains(lx, ly) || state >= 0)
                {
                    if (project::SwitchToPianoRoll(state, &error))
                        g_choosingMovie = false;
                }
            }
            InvalidateAll();
            return 0;
        }
        for (int i = 0; i < hotkeys::kActionCount && !handled; ++i)
        {
            if (!HotkeyBox(i).Contains(lx, ly))
                continue;
            handled = true;
            auto action = static_cast<hotkeys::Action>(i);
            if (right)
            {
                hotkeys::CancelCapture();
                hotkeys::Clear(action);
            }
            else if (hotkeys::Capturing() == i)
                hotkeys::CancelCapture();
            else
                hotkeys::StartCapture(action);
        }
        if (!handled && !right)
        {
            if (kWorkflowClassic.Contains(lx, ly))
                project::SetWorkflow(project::Workflow::Classic);
            else if (kWorkflowPianoRoll.Contains(lx, ly) && Classic())
            {
                hotkeys::CancelCapture();
                g_choosingMovie = true;  // ask which movie to start from
            }
            else if (kResetHotkeys.Contains(lx, ly))
                hotkeys::ResetDefaults();
            else if (kResetLayout.Contains(lx, ly))
                ResetLayout();
        }
        InvalidateAll();
        return 0;
    }
    }
    return DefWindowProcW(window, message, wParam, lParam);
}

// --------------------------------------------------------------------------
// Placement: every panel where it was put, relative to the game window,
// shown while the overlay is on (F1) and the game is in front. Runs on a
// 50 ms timer.
// --------------------------------------------------------------------------

void FindGameWindow()
{
    if (g_game && IsWindow(g_game))
        return;
    struct Search
    {
        HWND best;
        LONG area;
    } search{ nullptr, 0 };
    EnumWindows(
        [](HWND candidate, LPARAM param) -> BOOL {
            DWORD pid = 0;
            GetWindowThreadProcessId(candidate, &pid);
            if (pid != GetCurrentProcessId() || IsOurWindow(candidate) || !IsWindowVisible(candidate))
                return TRUE;
            RECT r;
            GetClientRect(candidate, &r);
            auto* s = reinterpret_cast<Search*>(param);
            if (r.right * r.bottom > s->area)
            {
                s->area = r.right * r.bottom;
                s->best = candidate;
            }
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&search));
    g_game = search.best;
}

void Layout()
{
    FindGameWindow();
    DWORD foregroundPid = 0;
    GetWindowThreadProcessId(GetForegroundWindow(), &foregroundPid);
    bool gameInFront = g_game && !IsIconic(g_game) && foregroundPid == GetCurrentProcessId();
    ++g_timelineTicks;
    if (!gameInFront || !g_shown)
    {
        if (g_chrome.window)
            ReleaseCapture();
        for (const Panel& panel : g_panels)
            if (panel.window && IsWindowVisible(panel.window))
                ShowWindow(panel.window, SW_HIDE);
        return;
    }

    UINT dpi = GetDpiForWindow(g_game);
    g_scale = dpi ? dpi / 96.0f : 1.0f;
    g_origin = { 0, 0 };
    ClientToScreen(g_game, &g_origin);
    RECT client{};
    GetClientRect(g_game, &client);
    PlaceDefaults(client);

    for (int id : g_order)  // back to front: the last one placed ends up on top
    {
        const Panel& panel = g_panels[id];
        if (!panel.window)
            continue;
        if ((id == kSettingsPanel && !g_settingsOpen) || (id == kPianoRollPanel && (!g_pianoRollOpen || Classic())))
        {
            if (IsWindowVisible(panel.window))
                ShowWindow(panel.window, SW_HIDE);
            continue;
        }
        Place(panel);
        // The branches panel draws GDI+ antialiased; 5 times a second is plenty.
        if ((id != kBranchesPanel && id != kPianoRollPanel) || g_timelineTicks % (id == kBranchesPanel ? 4 : 2) == 0)
            InvalidateRect(panel.window, nullptr, FALSE);
    }
}

// --------------------------------------------------------------------------
// Branches panel, classic workflow: the save states as a tree (timeline.cpp
// draws it).
// --------------------------------------------------------------------------

void PaintTimeline(HWND window)
{
    Panel& panel = PanelOf(window);
    g_unit = Unit(panel);
    PAINTSTRUCT ps;
    HDC screen = BeginPaint(window, &ps);
    RECT client;
    GetClientRect(window, &client);
    int width = client.right, height = client.bottom;
    HDC dc = CreateCompatibleDC(screen);
    HBITMAP bitmap = CreateCompatibleBitmap(screen, width, height);
    HGDIOBJ oldBitmap = SelectObject(dc, bitmap);

    std::vector<timeline::Node> nodes;
    for (const project::TreeNode& node : project::StateTree())
        nodes.push_back({ node.index, node.parent, node.frame, node.onMovie });
    int branches = 0;
    for (const timeline::Node& node : nodes)
    {
        bool leaf = true;
        for (const timeline::Node& other : nodes)
            if (other.parent == node.index)
                leaf = false;
        branches += leaf ? 1 : 0;
    }
    if (panel.collapsed)
        Fill(dc, { 0, 0, width, height }, kBackground);
    else
        timeline::Paint(dc, width, height, g_scale, nodes, project::SelectedState(), g_timelineView, &g_timelineInfo);
    char counts[64];
    snprintf(counts, sizeof(counts), "%d state%s, %d branch%s", static_cast<int>(nodes.size()),
             nodes.size() == 1 ? "" : "s", branches, branches == 1 ? "" : "es");
    DrawChrome(dc, width, height, panel, "Branches", counts, kDim);

    BitBlt(screen, 0, 0, width, height, dc, 0, 0, SRCCOPY);
    SelectObject(dc, oldBitmap);
    DeleteObject(bitmap);
    DeleteDC(dc);
    EndPaint(window, &ps);
}

int TimelineHit(POINT point)
{
    for (const timeline::Hit& hit : g_timelineInfo.nodes)
        if (PtInRect(&hit.rect, point))
            return hit.index;
    return -1;
}

// Leaves fit mode, keeping the tree where it is on screen.
void TimelineManual()
{
    if (!g_timelineView.fit)
        return;
    g_timelineView.fit = false;
    g_timelineView.zoom = g_timelineInfo.zoom;
    g_timelineView.panX = g_timelineInfo.originX - g_timelineInfo.area.left;
    g_timelineView.panY = g_timelineInfo.originY - g_timelineInfo.area.top;
}

// Zooms by `factor`, keeping the tree point under `at` (panel pixels) still.
void TimelineZoom(float factor, POINT at)
{
    TimelineManual();
    float zoom = g_timelineView.zoom * factor;
    if (zoom < timeline::kMinZoom)
        zoom = timeline::kMinZoom;
    if (zoom > timeline::kMaxZoom)
        zoom = timeline::kMaxZoom;
    float originX = g_timelineInfo.area.left + g_timelineView.panX;
    float originY = g_timelineInfo.area.top + g_timelineView.panY;
    float ratio = zoom / g_timelineView.zoom;
    originX = at.x - (at.x - originX) * ratio;
    originY = at.y - (at.y - originY) * ratio;
    g_timelineView.zoom = zoom;
    g_timelineView.panX = originX - g_timelineInfo.area.left;
    g_timelineView.panY = originY - g_timelineInfo.area.top;
    // Keep the info in step until the next paint (several wheel notches).
    g_timelineInfo.zoom = zoom;
    g_timelineInfo.originX = originX;
    g_timelineInfo.originY = originY;
}

POINT AreaCenter()
{
    const RECT& a = g_timelineInfo.area;
    return { (a.left + a.right) / 2, (a.top + a.bottom) / 2 };
}

LRESULT CALLBACK TimelineProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam)
{
    LRESULT result;
    if (CommonMessage(window, message, wParam, lParam, &result))
        return result;
    POINT point{ static_cast<short>(LOWORD(lParam)), static_cast<short>(HIWORD(lParam)) };
    switch (message)
    {
    case WM_PAINT:
        PaintTimeline(window);
        return 0;
    case WM_LBUTTONDOWN:
    case WM_RBUTTONDOWN:
    {
        if (message == WM_LBUTTONDOWN)
        {
            if (PtInRect(&g_timelineInfo.zoomIn, point))
                TimelineZoom(1.25f, AreaCenter());
            else if (PtInRect(&g_timelineInfo.zoomOut, point))
                TimelineZoom(0.8f, AreaCenter());
            else if (PtInRect(&g_timelineInfo.fit, point))
                g_timelineView.fit = true;
            else if (int index = TimelineHit(point); index >= 0)
                project::SelectState(index);
            else if (PtInRect(&g_timelineInfo.area, point))
                message = WM_RBUTTONDOWN;  // empty space: drag
            if (message == WM_LBUTTONDOWN)
            {
                InvalidateRect(window, nullptr, FALSE);
                InvalidateAll();
                return 0;
            }
        }
        // Right-click a state: play the branch to it.
        if (message == WM_RBUTTONDOWN)
        {
            if (int index = TimelineHit(point); index >= 0)
            {
                playback::PlayBranch(index);
                InvalidateRect(window, nullptr, FALSE);
                InvalidateAll();
                return 0;
            }
        }
        // Drag the tree around (right or left button on empty space).
        if (!PtInRect(&g_timelineInfo.area, point))
            return 0;
        TimelineManual();
        g_timelineDragging = true;
        g_dragStart = point;
        g_dragPanX = g_timelineView.panX;
        g_dragPanY = g_timelineView.panY;
        SetCapture(window);
        return 0;
    }
    case WM_MOUSEMOVE:
        if (g_timelineDragging)
        {
            g_timelineView.panX = g_dragPanX + (point.x - g_dragStart.x);
            g_timelineView.panY = g_dragPanY + (point.y - g_dragStart.y);
            InvalidateRect(window, nullptr, FALSE);
        }
        return 0;
    case WM_LBUTTONUP:
    case WM_RBUTTONUP:
        if (g_timelineDragging)
        {
            g_timelineDragging = false;
            ReleaseCapture();
        }
        return 0;
    case WM_LBUTTONDBLCLK:
    {
        int index = TimelineHit(point);
        if (index >= 0)
        {
            project::SelectState(index);  // select and load
            states::RequestLoad(index);
        }
        else if (PtInRect(&g_timelineInfo.area, point))
        {
            g_timelineView.fit = true;
        }
        InvalidateRect(window, nullptr, FALSE);
        InvalidateAll();
        return 0;
    }
    case WM_MOUSEWHEEL:
    {
        // Windows sends the wheel to the window under the cursor (the
        // default "scroll inactive windows" setting), even though this one
        // never has focus. The point is in screen coordinates.
        ScreenToClient(window, &point);
        int notches = GET_WHEEL_DELTA_WPARAM(wParam);
        TimelineZoom(static_cast<float>(pow(1.15, notches / 120.0)), point);
        InvalidateRect(window, nullptr, FALSE);
        return 0;
    }
    }
    return DefWindowProcW(window, message, wParam, lParam);
}

// --------------------------------------------------------------------------
// Branches panel, piano roll workflow: the saved branches, newest last.
// Click to select, double-click to load (it becomes the movie).
// --------------------------------------------------------------------------

bool Classic()
{
    return project::GetWorkflow() == project::Workflow::Classic;
}

constexpr Box kBranchNew{ 12, 30, 150, 22 };
constexpr Box kBranchLoad{ 166, 30, 90, 22 };
constexpr Box kBranchDelete{ 260, 30, 88, 22 };
constexpr int kBranchListY = 58, kBranchRowH = 22, kBranchFooterH = 40;
constexpr ULONGLONG kDeleteConfirmMs = 3000;

int BranchRows(int height)
{
    return std::max(1, (static_cast<int>(height / g_unit) - kBranchListY - kBranchFooterH) / kBranchRowH);
}

void PaintBranches(HWND window)
{
    Panel& panel = PanelOf(window);
    g_unit = Unit(panel);
    PAINTSTRUCT ps;
    HDC screen = BeginPaint(window, &ps);
    RECT client;
    GetClientRect(window, &client);
    int width = client.right, height = client.bottom;
    HDC dc = CreateCompatibleDC(screen);
    HBITMAP bitmap = CreateCompatibleBitmap(screen, width, height);
    HGDIOBJ oldBitmap = SelectObject(dc, bitmap);
    HFONT font = CreateFontW(-S(14), 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0,
                             L"Segoe UI");
    HGDIOBJ oldFont = SelectObject(dc, font);
    SetBkMode(dc, TRANSPARENT);
    Fill(dc, { 0, 0, width, height }, kBackground);

    std::vector<project::BranchInfo> branches = project::Branches();
    int count = static_cast<int>(branches.size());
    int selected = project::SelectedBranch();
    if (!panel.collapsed)
    {
        char label[64];
        WithKey(label, sizeof(label), "New branch", hotkeys::kSaveState);
        Button(dc, kBranchNew, label);
        WithKey(label, sizeof(label), "Load", hotkeys::kLoadState);
        Button(dc, kBranchLoad, label);
        bool armed = g_deleteArmed >= 0 && GetTickCount64() - g_deleteArmedAt < kDeleteConfirmMs;
        Button(dc, kBranchDelete, armed ? "Sure?" : "Delete", armed);

        int rows = BranchRows(height);
        g_branchTop = std::clamp(g_branchTop, 0, std::max(0, count - rows));
        int right = static_cast<int>(width / g_unit) - 12;
        if (count == 0)
            Text(dc, "No branches yet. New branch keeps the movie as it is now, with a save state at the current "
                     "frame, so you can come back to it.",
                 { S(12), S(kBranchListY), S(right), S(kBranchListY + 80) }, kDim, DT_LEFT | DT_WORDBREAK);
        for (int row = 0; row < rows && g_branchTop + row < count; ++row)
        {
            int index = g_branchTop + row;
            int y = kBranchListY + row * kBranchRowH;
            RECT r{ S(12), S(y), S(right), S(y + kBranchRowH - 2) };
            bool isSelected = index == selected;
            Fill(dc, r, isSelected ? kAccent : (row % 2 ? kControl : RGB(36, 36, 44)));
            char text[160];
            if (!project::BranchLabel(index, text, sizeof(text)))
                continue;
            char length[48];
            snprintf(length, sizeof(length), "%d frames", branches[index].length);
            COLORREF color = isSelected ? kOnAccent : kText;
            RECT textRect = r;
            textRect.left += S(8);
            textRect.right -= S(8);
            Text(dc, text, textRect, color, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
            Text(dc, length, textRect, isSelected ? kOnAccent : kDim, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
        }
        int footer = static_cast<int>(height / g_unit) - kBranchFooterH + 4;
        Text(dc, "Double-click to load one: it becomes the movie.", { S(12), S(footer), S(right), S(footer + 18) },
             kDim, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        char anchors[96];
        snprintf(anchors, sizeof(anchors), "%d automatic save states on the movie", project::AnchorCount());
        Text(dc, anchors, { S(12), S(footer + 18), S(right), S(footer + 36) }, kDim,
             DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    }
    char counts[64];
    snprintf(counts, sizeof(counts), "%d branch%s", count, count == 1 ? "" : "es");
    DrawChrome(dc, width, height, panel, "Branches", counts, kDim);

    BitBlt(screen, 0, 0, width, height, dc, 0, 0, SRCCOPY);
    SelectObject(dc, oldFont);
    DeleteObject(font);
    SelectObject(dc, oldBitmap);
    DeleteObject(bitmap);
    DeleteDC(dc);
    EndPaint(window, &ps);
}

LRESULT CALLBACK BranchesProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam)
{
    if (Classic())
        return TimelineProc(window, message, wParam, lParam);
    LRESULT result;
    if (CommonMessage(window, message, wParam, lParam, &result))
        return result;
    int lx = static_cast<int>(static_cast<short>(LOWORD(lParam)) / g_unit);
    int ly = static_cast<int>(static_cast<short>(HIWORD(lParam)) / g_unit);
    switch (message)
    {
    case WM_PAINT:
        PaintBranches(window);
        return 0;
    case WM_LBUTTONDOWN:
    case WM_LBUTTONDBLCLK:
    {
        RECT client;
        GetClientRect(window, &client);
        bool armed = g_deleteArmed >= 0 && GetTickCount64() - g_deleteArmedAt < kDeleteConfirmMs;
        if (kBranchNew.Contains(lx, ly))
            states::RequestSave();
        else if (kBranchLoad.Contains(lx, ly))
            states::RequestLoad(-1);
        else if (kBranchDelete.Contains(lx, ly))
        {
            int selected = project::SelectedBranch();
            if (armed && g_deleteArmed == selected)
            {
                project::DeleteBranch(selected);
                g_deleteArmed = -1;
            }
            else if (selected >= 0)
            {
                g_deleteArmed = selected;
                g_deleteArmedAt = GetTickCount64();
            }
        }
        else if (ly >= kBranchListY && lx >= 12)
        {
            int index = g_branchTop + (ly - kBranchListY) / kBranchRowH;
            if ((ly - kBranchListY) / kBranchRowH < BranchRows(client.bottom) && index < project::BranchCount())
            {
                project::SelectBranch(index);
                if (message == WM_LBUTTONDBLCLK)
                    states::RequestLoad(index);
            }
        }
        InvalidateAll();
        return 0;
    }
    case WM_MOUSEWHEEL:
        g_branchTop -= GET_WHEEL_DELTA_WPARAM(wParam) / WHEEL_DELTA * 3;
        if (g_branchTop < 0)
            g_branchTop = 0;
        InvalidateRect(window, nullptr, FALSE);
        return 0;
    }
    return DefWindowProcW(window, message, wParam, lParam);
}

// --------------------------------------------------------------------------
// The window thread
// --------------------------------------------------------------------------

HWND CreatePanel(const wchar_t* className, const wchar_t* title, PanelId id)
{
    const Panel& panel = g_panels[id];
    HWND window = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_LAYERED, className,
                                  title, WS_POPUP, 0, 0, panel.baseW, panel.baseH, nullptr, nullptr,
                                  GetModuleHandleW(nullptr), nullptr);
    if (window)
    {
        SetWindowLongPtrW(window, GWLP_USERDATA, id);
        SetLayeredWindowAttributes(window, 0, 238, LWA_ALPHA);
    }
    g_panels[id].window = window;
    return window;
}

void RegisterPanelClass(const wchar_t* name, WNDPROC proc)
{
    WNDCLASSW wc{};
    wc.style = CS_DBLCLKS;  // double-click a title bar: collapse
    wc.lpfnWndProc = proc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));  // IDC_ARROW
    wc.lpszClassName = name;
    RegisterClassW(&wc);
}

DWORD WINAPI WindowThread(LPVOID)
{
    // The file dialogs need COM on this thread.
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    timeline::Startup();
    LoadLayout();
    RegisterPanelClass(L"Rivals2TasInput", InputProc);
    RegisterPanelClass(L"Rivals2TasStates", StatesProc);
    RegisterPanelClass(L"Rivals2TasBranches", BranchesProc);
    RegisterPanelClass(L"Rivals2TasSettings", SettingsProc);
    RegisterPanelClass(L"Rivals2TasPianoRoll", PianoRollProc);

    if (!CreatePanel(L"Rivals2TasInput", L"Rivals 2 TAS - Player 1", kPlayer1Panel))
        return 1;
    CreatePanel(L"Rivals2TasInput", L"Rivals 2 TAS - Player 2", kPlayer2Panel);
    CreatePanel(L"Rivals2TasStates", L"Rivals 2 TAS - Project & branches", kStatesPanel);
    CreatePanel(L"Rivals2TasBranches", L"Rivals 2 TAS - Branches", kBranchesPanel);
    CreatePanel(L"Rivals2TasSettings", L"Rivals 2 TAS - Settings", kSettingsPanel);
    CreatePanel(L"Rivals2TasPianoRoll", L"Rivals 2 TAS - Piano roll", kPianoRollPanel);
    SetTimer(g_panels[kPlayer1Panel].window, 1, 50, nullptr);  // Layout()
    MSG message;
    while (GetMessageW(&message, nullptr, 0, 0) > 0)
    {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
    return 0;
}

}  // namespace

void Start()
{
    if (HANDLE thread = CreateThread(nullptr, 0, WindowThread, nullptr, 0, nullptr))
        CloseHandle(thread);
}

void TogglePianoRoll()
{
    // From the hotkey thread: Layout() shows or hides it.
    g_pianoRollOpen = !g_pianoRollOpen;
}

void Toggle()
{
    g_shown = !g_shown;
    if (!g_shown)
        hotkeys::CancelCapture();
}

bool InputShown(int player)
{
    return player >= 0 && player < kPlayers && g_shown;
}

bool OverrideActive(int player)
{
    return InputShown(player);
}

void ApplyTo(int index, uint8_t* bytes, uint64_t bits)
{
    if (index < 0 || index >= kPlayers || bits < static_cast<uint64_t>(kActionBitsEnd))
        return;
    PlayerInput& player = g_players[index];
    int x = player.x, y = player.y;
    uint32_t toggles = player.toggles;
    bool shield = (toggles >> kShieldIndex) & 1;

    // The analog axes (see GetAxis). The game turns the right stick into
    // actions itself, using the player's right-stick setting.
    PutAxis(bytes, kLeftX, x);
    PutAxis(bytes, kLeftY, y);
    PutAxis(bytes, kRightX, player.rx);
    PutAxis(bytes, kRightY, player.ry);
    PutAxis(bytes, kLeftTrigger, 0);
    PutAxis(bytes, kRightTrigger, shield ? 127 : 0);  // Shield: right trigger fully in
    PutAxis(bytes, kLeftXCopy, x);
    PutAxis(bytes, kLeftYCopy, y);

    for (int bit = kActionBitsBegin; bit < kActionBitsEnd; ++bit)
        PutBits(bytes, bit, 1, 0);
    for (int i = 0; i < kActionCount; ++i)
        if ((toggles >> i) & 1)
            PutBits(bytes, kActions[i].bit, 1, 1);
    if ((toggles >> kFlickToggle) & 1)
    {
        if (x >= 120 || x <= -120)
            PutBits(bytes, x > 0 ? kBitRightHard : kBitLeftHard, 1, 1);
        if (y >= 120 || y <= -120)
            PutBits(bytes, y > 0 ? kBitUpHard : kBitDownHard, 1, 1);
    }
}

void SetLive(int index, const uint8_t* bytes, uint64_t bits)
{
    if (index < 0 || index >= kPlayers)
        return;
    PlayerInput& player = g_players[index];
    size_t count = static_cast<size_t>((bits + 7) / 8);
    if (count > sizeof(player.live))
        count = sizeof(player.live);
    AcquireSRWLockExclusive(&player.liveLock);
    memset(player.live, 0, sizeof(player.live));
    memcpy(player.live, bytes, count);
    player.liveBits = bits;
    ReleaseSRWLockExclusive(&player.liveLock);
}

void SetStatus(bool paused, bool gameFrameAdvance, int serverFrame)
{
    g_paused = paused;
    g_gameAdvance = gameFrameAdvance;
    g_frame = serverFrame;
}

}  // namespace overlay
