// The timeline view. See timeline.h. Drawn with GDI+ for anti-aliased curves
// and rounded nodes.
//
// Layout: a tidy tree, root at the top. Leaves take the next column in
// depth-first order (children by frame); a parent sits centered over its
// children. The tree is scaled down to fit the panel when it's large.

#include "timeline.h"

#include <objidl.h>
#include <gdiplus.h>

#include <algorithm>
#include <cstdio>
#include <string>

namespace timeline
{
namespace
{

using namespace Gdiplus;

// Logical units (scaled by DPI, and down to fit).
constexpr float kNodeW = 66, kNodeH = 42, kColumn = 82, kRow = 78, kRadius = 9;
constexpr float kTop = 56, kBottom = 54, kSide = 14, kPad = 10;

const Color kBackground(255, 24, 24, 30);
const Color kBorder(255, 80, 80, 92);
const Color kText(255, 232, 232, 238);
const Color kDim(255, 150, 150, 162);
const Color kAccent(255, 255, 140, 40);
const Color kAccentLight(255, 255, 196, 130);
const Color kNodeFill(255, 44, 44, 54);
const Color kNodeBorder(255, 92, 92, 106);
const Color kEdge(255, 86, 86, 100);
const Color kDark(255, 20, 20, 24);

ULONG_PTR g_token = 0;

void RoundedRect(GraphicsPath& path, RectF r, float radius)
{
    float d = radius * 2;
    path.AddArc(r.X, r.Y, d, d, 180, 90);
    path.AddArc(r.X + r.Width - d, r.Y, d, d, 270, 90);
    path.AddArc(r.X + r.Width - d, r.Y + r.Height - d, d, d, 0, 90);
    path.AddArc(r.X, r.Y + r.Height - d, d, d, 90, 90);
    path.CloseFigure();
}

void DrawText(Graphics& g, const wchar_t* text, const Font& font, const Color& color, RectF box,
              StringAlignment horizontal = StringAlignmentNear, StringAlignment vertical = StringAlignmentCenter)
{
    StringFormat format;
    format.SetAlignment(horizontal);
    format.SetLineAlignment(vertical);
    format.SetTrimming(StringTrimmingEllipsisCharacter);
    format.SetFormatFlags(StringFormatFlagsNoWrap);
    SolidBrush brush(color);
    g.DrawString(text, -1, &font, box, &format, &brush);
}

struct Placed
{
    float x = 0;  // column (center)
    int depth = 0;
    std::vector<int> children;  // positions in `nodes`
};

}  // namespace

void Startup()
{
    if (!g_token)
    {
        GdiplusStartupInput input;
        GdiplusStartup(&g_token, &input, nullptr);
    }
}

void Paint(HDC dc, int width, int height, float scale, const std::vector<Node>& nodes, int selected,
           const View& view, Info* info)
{
    info->nodes.clear();
    Graphics g(dc);
    g.SetSmoothingMode(SmoothingModeAntiAlias);
    g.SetTextRenderingHint(TextRenderingHintClearTypeGridFit);
    g.SetPixelOffsetMode(PixelOffsetModeHalf);

    auto S = [scale](float v) { return v * scale; };
    SolidBrush background(kBackground);
    g.FillRectangle(&background, 0, 0, width, height);
    Pen outline(kBorder, 1);
    g.DrawRectangle(&outline, 0.5f, 0.5f, width - 1.0f, height - 1.0f);

    FontFamily family(L"Segoe UI");
    Font body(&family, S(12), FontStyleRegular, UnitPixel);
    Font caption(&family, S(10.5f), FontStyleRegular, UnitPixel);

    // ---- Layout ---------------------------------------------------------
    int count = static_cast<int>(nodes.size());
    std::vector<Placed> placed(count);
    std::vector<int> roots;
    auto position = [&](int stateIndex) {
        for (int i = 0; i < count; ++i)
            if (nodes[i].index == stateIndex)
                return i;
        return -1;
    };
    for (int i = 0; i < count; ++i)
    {
        int parent = nodes[i].parent >= 0 ? position(nodes[i].parent) : -1;
        (parent >= 0 ? placed[parent].children : roots).push_back(i);
    }
    auto byFrame = [&](int a, int b) {
        return nodes[a].frame != nodes[b].frame ? nodes[a].frame < nodes[b].frame : nodes[a].index < nodes[b].index;
    };
    std::sort(roots.begin(), roots.end(), byFrame);
    for (Placed& p : placed)
        std::sort(p.children.begin(), p.children.end(), byFrame);

    float nextColumn = 0;
    int maxDepth = 0, leaves = 0;
    // Depth-first; returns the node's column.
    auto layout = [&](auto& self, int i, int depth) -> float {
        placed[i].depth = depth;
        maxDepth = depth > maxDepth ? depth : maxDepth;
        if (placed[i].children.empty())
        {
            ++leaves;
            placed[i].x = nextColumn;
            nextColumn += 1;
            return placed[i].x;
        }
        float first = 0, last = 0;
        for (size_t c = 0; c < placed[i].children.size(); ++c)
        {
            float x = self(self, placed[i].children[c], depth + 1);
            if (c == 0)
                first = x;
            last = x;
        }
        placed[i].x = (first + last) / 2;
        return placed[i].x;
    };
    for (size_t r = 0; r < roots.size(); ++r)
    {
        if (r)
            nextColumn += 0.35f;  // a little air between separate trees (matches)
        layout(layout, roots[r], 0);
    }

    // ---- Where the tree goes ------------------------------------------------
    RectF area(S(4), S(kTop), width - S(8), height - S(kTop) - S(kBottom));
    info->area = { static_cast<LONG>(area.X), static_cast<LONG>(area.Y), static_cast<LONG>(area.X + area.Width),
                   static_cast<LONG>(area.Y + area.Height) };
    float treeW = count ? (nextColumn - 1) * kColumn + kNodeW : kNodeW;
    float treeH = maxDepth * kRow + kNodeH;
    float zoom, originX, originY;
    if (view.fit)
    {
        // The whole tree, at most 100%, centered across and near the top.
        float availW = area.Width - S(2 * kSide), availH = area.Height - S(2 * kPad);
        zoom = 1.0f;
        if (treeW * scale * zoom > availW)
            zoom = availW / (treeW * scale);
        if (treeH * scale * zoom > availH)
            zoom = availH / (treeH * scale);
        zoom = (std::max)(zoom, kMinZoom);
        originX = area.X + (area.Width - treeW * scale * zoom) / 2;
        originY = area.Y + S(kPad);
    }
    else
    {
        zoom = view.zoom;
        originX = area.X + view.panX;
        originY = area.Y + view.panY;
    }
    info->zoom = zoom;
    info->originX = originX;
    info->originY = originY;
    float unit = scale * zoom;

    // ---- Header -----------------------------------------------------------
    // (The title bar, with the counts, is overlay.cpp's.)

    // Zoom controls, right of the second row: 100%  [-] [+] [Fit]
    float by = S(29), bh = S(19);
    RectF fitBox(width - S(kSide) - S(34), by, S(34), bh);
    RectF inBox(fitBox.X - S(4) - S(22), by, S(22), bh);
    RectF outBox(inBox.X - S(4) - S(22), by, S(22), bh);
    auto button = [&](const RectF& box, const wchar_t* label, bool lit, RECT* rect) {
        GraphicsPath path;
        RoundedRect(path, box, S(4));
        SolidBrush fill(lit ? kAccent : kNodeFill);
        g.FillPath(&fill, &path);
        Pen pen(kNodeBorder, 1);
        g.DrawPath(&pen, &path);
        DrawText(g, label, body, lit ? kDark : kText, box, StringAlignmentCenter);
        *rect = { static_cast<LONG>(box.X), static_cast<LONG>(box.Y), static_cast<LONG>(box.X + box.Width),
                  static_cast<LONG>(box.Y + box.Height) };
    };
    button(outBox, L"\x2212", false, &info->zoomOut);
    button(inBox, L"+", false, &info->zoomIn);
    button(fitBox, L"Fit", view.fit, &info->fit);
    wchar_t percent[16];
    swprintf_s(percent, L"%d%%", static_cast<int>(zoom * 100 + 0.5f));
    DrawText(g, percent, caption, kDim, RectF(outBox.X - S(46), by, S(42), bh), StringAlignmentFar);
    DrawText(g, L"Drag to move  \x00B7  wheel to zoom", caption, kDim,
             RectF(S(kSide), by, outBox.X - S(48) - S(kSide), bh));
    Pen rule(Color(255, 56, 56, 68), 1);
    g.DrawLine(&rule, S(kSide), S(kTop) - S(4), width - S(kSide), S(kTop) - S(4));
    g.DrawLine(&rule, S(kSide), height - S(kBottom) + S(2), width - S(kSide), height - S(kBottom) + S(2));

    // ---- Legend and hints -----------------------------------------------------
    float legendY = height - S(kBottom) + S(9);
    float lx = S(kSide);
    {
        GraphicsPath path;
        RoundedRect(path, RectF(lx, legendY + S(2), S(18), S(12)), S(3));
        SolidBrush fill(kNodeFill);
        g.FillPath(&fill, &path);
        Pen pen(kAccent, S(1.6f));
        g.DrawPath(&pen, &path);
        DrawText(g, L"On the movie", caption, kDim, RectF(lx + S(24), legendY, S(90), S(16)));
        lx += S(108);
        GraphicsPath sel;
        RoundedRect(sel, RectF(lx, legendY + S(2), S(18), S(12)), S(3));
        SolidBrush accent(kAccent);
        g.FillPath(&accent, &sel);
        DrawText(g, L"Selected", caption, kDim, RectF(lx + S(24), legendY, S(70), S(16)));
        lx += S(86);
        Pen edge(kEdge, S(2));
        g.DrawLine(&edge, lx, legendY + S(8), lx + S(18), legendY + S(8));
        DrawText(g, L"+frames between", caption, kDim, RectF(lx + S(24), legendY, S(110), S(16)));
    }
    DrawText(g, L"Click: select  \x00B7  double-click: load  \x00B7  right-click: play the branch to it", caption, kDim,
             RectF(S(kSide), legendY + S(20), width - S(2 * kSide), S(16)));

    if (count == 0)
    {
        DrawText(g, L"No save states yet", body, kText, RectF(0, S(kTop) + S(40), (REAL)width, S(20)),
                 StringAlignmentCenter);
        DrawText(g, L"Num7 saves one. Branches appear as you load and save.", caption, kDim,
                 RectF(0, S(kTop) + S(62), (REAL)width, S(18)), StringAlignmentCenter);
        return;
    }

    // ---- Tree (clipped to its area) ---------------------------------------------
    g.SetClip(area);
    auto nodeRect = [&](int i) {
        float cx = originX + (placed[i].x * kColumn + kNodeW / 2) * unit;
        float top = originY + placed[i].depth * kRow * unit;
        return RectF(cx - kNodeW * unit / 2, top, kNodeW * unit, kNodeH * unit);
    };
    auto line = [&](float width) { return (std::max)(1.0f, width * unit); };

    bool labels = zoom >= 0.7f;
    Font edgeFont(&family, (std::max)(9.0f * scale, 10.5f * unit), FontStyleRegular, UnitPixel);
    for (int i = 0; i < count; ++i)
    {
        for (int child : placed[i].children)
        {
            RectF a = nodeRect(i), b = nodeRect(child);
            PointF p0(a.X + a.Width / 2, a.Y + a.Height), p3(b.X + b.Width / 2, b.Y);
            float bend = (p3.Y - p0.Y) * 0.55f;
            bool path = nodes[i].onMovie && nodes[child].onMovie;
            Pen pen(path ? kAccent : kEdge, path ? line(2.4f) : line(2));
            g.DrawBezier(&pen, p0, PointF(p0.X, p0.Y + bend), PointF(p3.X, p3.Y - bend), p3);
            if (!labels)
                continue;
            wchar_t delta[24];
            swprintf_s(delta, L"+%d", nodes[child].frame - nodes[i].frame);
            RectF measured;
            g.MeasureString(delta, -1, &edgeFont, PointF(0, 0), &measured);
            float mx = (p0.X + p3.X) / 2, my = (p0.Y + p3.Y) / 2;
            RectF pill(mx - measured.Width / 2 - S(3), my - measured.Height / 2, measured.Width + S(6),
                       measured.Height);
            GraphicsPath pillPath;
            RoundedRect(pillPath, pill, pill.Height / 2);
            SolidBrush pillFill(kBackground);
            g.FillPath(&pillFill, &pillPath);
            DrawText(g, delta, edgeFont, path ? kAccentLight : kDim, pill, StringAlignmentCenter);
        }
    }

    Font number(&family, 15 * unit, FontStyleBold, UnitPixel);
    Font frameFont(&family, 10.5f * unit, FontStyleRegular, UnitPixel);
    for (int i = 0; i < count; ++i)
    {
        RectF r = nodeRect(i);
        if (!r.IntersectsWith(area))
            continue;
        bool isSelected = nodes[i].index == selected;
        GraphicsPath shadow;
        RoundedRect(shadow, RectF(r.X + 1.5f * unit, r.Y + 2.5f * unit, r.Width, r.Height), kRadius * unit);
        SolidBrush shadowBrush(Color(110, 0, 0, 0));
        g.FillPath(&shadowBrush, &shadow);

        GraphicsPath path;
        RoundedRect(path, r, kRadius * unit);
        SolidBrush fill(isSelected ? kAccent : kNodeFill);
        g.FillPath(&fill, &path);
        if (nodes[i].onMovie)
        {
            Pen pen(isSelected ? kAccentLight : kAccent, line(2));
            g.DrawPath(&pen, &path);
        }
        else
        {
            Pen pen(kNodeBorder, line(1));
            g.DrawPath(&pen, &path);
        }

        wchar_t label[16], frame[24];
        swprintf_s(label, L"%d", nodes[i].index + 1);
        swprintf_s(frame, L"f %d", nodes[i].frame);
        DrawText(g, label, number, isSelected ? kDark : kText,
                 RectF(r.X, r.Y + r.Height * 0.08f, r.Width, r.Height * 0.5f), StringAlignmentCenter);
        if (zoom >= 0.5f)
            DrawText(g, frame, frameFont, isSelected ? Color(255, 60, 36, 10) : kDim,
                     RectF(r.X, r.Y + r.Height * 0.52f, r.Width, r.Height * 0.4f), StringAlignmentCenter);

        RECT hit{ static_cast<LONG>(r.X), static_cast<LONG>(r.Y), static_cast<LONG>(r.X + r.Width),
                  static_cast<LONG>(r.Y + r.Height) };
        IntersectRect(&hit, &hit, &info->area);
        info->nodes.push_back({ nodes[i].index, hit });
    }
    g.ResetClip();
}

}  // namespace timeline
