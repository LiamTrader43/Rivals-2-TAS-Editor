// Renders the overlay's panels to PNGs with the tool's own drawing code
// (overlay.cpp + timeline.cpp), plus a banner, for the README.
// Build: cmake --build build --config Release --target tas_screenshots
// Run:   build\bin\Rivals2Screenshots.exe docs

#define NOMINMAX
#include <windows.h>
#include <objidl.h>
#include <gdiplus.h>

// Paint into our bitmap instead of a window.
namespace harness
{
HDC g_target = nullptr;
int g_width = 0, g_height = 0;
HDC BeginPaint(HWND, PAINTSTRUCT*) { return g_target; }
BOOL EndPaint(HWND, const PAINTSTRUCT*) { return TRUE; }
BOOL GetClientRect(HWND, RECT* r)
{
    *r = { 0, 0, g_width, g_height };
    return TRUE;
}
}  // namespace harness
#define BeginPaint harness::BeginPaint
#define EndPaint harness::EndPaint
#define GetClientRect harness::GetClientRect

#include "overlay.cpp"

#undef BeginPaint
#undef EndPaint
#undef GetClientRect

#include <string>
#include <vector>

// --- Stubs for what overlay.cpp and pianoroll.cpp link against -------------
namespace
{
int g_hitboxes = 1;
project::Workflow g_workflow = project::Workflow::PianoRoll;
std::vector<project::TreeNode> g_tree;  // classic
// Sample branches: name, frame, length.
const project::BranchInfo kBranches[] = {
    { L"20261213-141502_f0", 0, 1204 },          { L"20261213-143940_f640", 640, 2210 },
    { L"20261213-150318_f1180", 1180, 2675 },    { L"20261213-152701_f1520", 1520, 3302 },
    { L"20261213-154207_f2890", 2890, 4231 },
};
constexpr int kBranchCount = sizeof(kBranches) / sizeof(kBranches[0]);
constexpr int kMovieFrames = 4231;
constexpr int kCurrentFrame = 145;

// A made-up movie for the piano roll: a short hop, an aerial, a strong and
// a shield around the current frame.
void SampleInput(int frame, int player, uint8_t* out)
{
    using namespace inputs;
    memset(out, 0, 32);
    auto between = [&](int a, int b) { return frame >= a && frame <= b; };
    if (player == 1)
    {
        if (between(130, 160))
            PutLeftStick(out, -64, 0);
        if (between(150, 152))
            SetToggle(out, kShieldIndex, true);
        return;
    }
    int x = 0, y = 0;
    if (between(100, 141)) x = 127;
    if (between(142, 146)) { x = 100; y = 40; }
    if (between(147, 152)) x = 127;
    if (between(153, 156)) { x = 0; y = -127; }
    PutLeftStick(out, x, y);
    if (between(139, 141)) SetToggle(out, 0, true);  // Jump
    if (between(143, 146)) SetToggle(out, 1, true);  // Attack
    if (between(148, 150)) SetToggle(out, 3, true);  // Strong
    if (between(149, 150)) SetToggle(out, kFlickToggle, true);
    if (between(154, 155)) SetToggle(out, kFlickToggle, true);
    if (between(157, 159)) SetToggle(out, kShieldIndex, true);
    if (between(160, 161)) SetToggle(out, 6, true);  // Grab
    if (between(158, 159)) { PutAxis(out, kRightX, 0); PutAxis(out, kRightY, 127); }
}
}  // namespace
namespace project
{
bool New(const std::wstring&) { return false; }
bool Open(const std::wstring&) { return false; }
bool SaveAs(const std::wstring&) { return false; }
bool SaveNow() { return false; }
std::wstring Folder() { return L""; }
Workflow GetWorkflow() { return g_workflow; }
void SetWorkflow(Workflow workflow) { g_workflow = workflow; }
void Describe(char* out, size_t size)
{
    snprintf(out, size, g_workflow == Workflow::Classic ? "Combo.r2m: 22 states, 4231 frames"
                                                        : "Combo.r2m: 5 branches, 4231 frames");
}
void Message(char* out, size_t size)
{
    snprintf(out, size, g_workflow == Workflow::Classic ? "Opened Combo.r2m (classic, 22 states, 4231 frames)"
                                                        : "Opened Combo.r2m (piano roll, 5 branches, 4231 frames)");
}
int SelectedBranch() { return 3; }
void SelectBranch(int) {}
int SelectedState() { return 21; }
void SelectState(int) {}
std::vector<TreeNode> StateTree() { return g_tree; }
int StateFrame(int index) { return index >= 0 && index < static_cast<int>(g_tree.size()) ? g_tree[index].frame : -1; }
bool SwitchToPianoRoll(int, const char**) { return true; }
bool StateLabel(int index, char* out, size_t size)
{
    snprintf(out, size, "%d/22  12/12 15:42:07  frame 4231", index + 1);
    return true;
}
bool ReadOnly() { return g_workflow == Workflow::PianoRoll; }
std::vector<BranchInfo> Branches() { return { std::begin(kBranches), std::end(kBranches) }; }
int BranchCount() { return kBranchCount; }
bool DeleteBranch(int) { return false; }
bool BranchLabel(int index, char* out, size_t size)
{
    if (index < 0 || index >= kBranchCount)
        return false;
    int y, mo, d, h, mi, sec, frame;
    swscanf_s(kBranches[index].name.c_str(), L"%4d%2d%2d-%2d%2d%2d_f%d", &y, &mo, &d, &h, &mi, &sec, &frame);
    snprintf(out, size, "%d/%d  %02d/%02d %02d:%02d:%02d  frame %d", index + 1, kBranchCount, mo, d, h, mi, sec,
             kBranches[index].frame);
    return true;
}
int AnchorCount() { return 1 + kCurrentFrame / kAnchorInterval; }
std::vector<int> AnchorFrames(int first, int last)
{
    std::vector<int> out;
    for (int f = 0; f <= kCurrentFrame; f += kAnchorInterval)
        if (f >= first && f <= last)
            out.push_back(f);
    return out;
}
int MovieFrames() { return kMovieFrames; }
uint64_t MovieVersion() { return 1; }
bool MovieInput(int frame, int player, uint8_t* out, size_t, uint64_t* bits)
{
    if (frame < 0 || frame >= kMovieFrames || player < 0 || player > 1)
        return false;
    SampleInput(frame, player, out);
    *bits = 147;
    return true;
}
bool EditableInput(int frame, int player, uint8_t* out, size_t size, uint64_t* bits)
{
    return MovieInput(frame, player, out, size, bits);
}
bool EditMovie(int, int, const uint8_t*, uint64_t) { return true; }
int TimelineFrame() { return kCurrentFrame; }
}  // namespace project
namespace states
{
void RequestSave() {}
void RequestLoad(int) {}
int Selected() { return g_workflow == project::Workflow::Classic ? 21 : 3; }
void SelectRelative(int) {}
bool Label(int index, char* out, size_t size)
{
    return g_workflow == project::Workflow::Classic ? project::StateLabel(index, out, size)
                                                     : project::BranchLabel(index, out, size);
}
void LastMessage(char* out, size_t size)
{
    snprintf(out, size, g_workflow == project::Workflow::Classic ? "Saved a new state at frame 4231" : "Loaded branch 4");
}
}  // namespace states
namespace playback
{
void ToggleMode() {}
bool Active() { return true; }
void PlayBranch(int) {}
void Describe(char* out, size_t size)
{
    if (g_workflow == project::Workflow::Classic)
        snprintf(out, size, "Read+write: recording frame 4231");
    else
        snprintf(out, size, "Read-only: playing frame %d / %d", kCurrentFrame, kMovieFrames - 1);
}
void BeforeEdit() {}
void SeekTo(int) {}
int SeekTarget() { return -1; }
}  // namespace playback
void display::SetHitboxes(bool shown) { g_hitboxes = shown ? 1 : 0; }
int display::Hitboxes() { return g_hitboxes; }

// --- Output ----------------------------------------------------------------
namespace
{
CLSID PngEncoder()
{
    UINT count = 0, size = 0;
    Gdiplus::GetImageEncodersSize(&count, &size);
    std::vector<uint8_t> buffer(size);
    auto* encoders = reinterpret_cast<Gdiplus::ImageCodecInfo*>(buffer.data());
    Gdiplus::GetImageEncoders(count, size, encoders);
    for (UINT i = 0; i < count; ++i)
        if (wcscmp(encoders[i].MimeType, L"image/png") == 0)
            return encoders[i].Clsid;
    return CLSID{};
}

bool SavePng(HBITMAP bitmap, const std::wstring& path)
{
    Gdiplus::Bitmap image(bitmap, nullptr);
    CLSID png = PngEncoder();
    bool ok = image.Save(path.c_str(), &png, nullptr) == Gdiplus::Ok;
    wprintf(L"%s %ls\n", ok ? L"wrote" : L"FAILED", path.c_str());
    return ok;
}

struct Shot
{
    HBITMAP bitmap;
    int width, height;
};

// One panel at the given logical size, drawn by its real paint function.
template <typename Paint>
Shot Render(overlay::PanelId id, int w, int h, Paint paint)
{
    using namespace overlay;
    Panel& panel = g_panels[id];
    panel.w = w;
    panel.h = h;
    panel.window = reinterpret_cast<HWND>(static_cast<uintptr_t>(id + 1));
    int width = Round(panel.w * g_scale), height = Round(panel.h * g_scale);

    HDC screen = GetDC(nullptr);
    HDC dc = CreateCompatibleDC(screen);
    HBITMAP bitmap = CreateCompatibleBitmap(screen, width, height);
    HGDIOBJ old = SelectObject(dc, bitmap);
    harness::g_target = dc;
    harness::g_width = width;
    harness::g_height = height;
    paint(panel.window);
    SelectObject(dc, old);
    DeleteDC(dc);
    ReleaseDC(nullptr, screen);
    return { bitmap, width, height };
}

void Blit(HDC dst, int x, int y, const Shot& shot)
{
    HDC src = CreateCompatibleDC(dst);
    HGDIOBJ old = SelectObject(src, shot.bitmap);
    BitBlt(dst, x, y, shot.width, shot.height, src, 0, 0, SRCCOPY);
    SelectObject(src, old);
    DeleteDC(src);
}

// A drop shadow under a panel, drawn with GDI+ on the canvas.
void Shadow(Gdiplus::Graphics& g, int x, int y, int w, int h)
{
    for (int i = 12; i >= 1; --i)
    {
        Gdiplus::SolidBrush brush(Gdiplus::Color(static_cast<BYTE>(10), 0, 0, 0));
        g.FillRectangle(&brush, x - i + 6, y - i + 10, w + 2 * i, h + 2 * i);
    }
}

void SaveComposite(const std::wstring& path, const std::vector<std::pair<POINT, Shot>>& placed, int width,
                   int height)
{
    HDC screen = GetDC(nullptr);
    HDC dc = CreateCompatibleDC(screen);
    HBITMAP canvas = CreateCompatibleBitmap(screen, width, height);
    HGDIOBJ old = SelectObject(dc, canvas);
    {
        Gdiplus::Graphics g(dc);
        g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
        Gdiplus::LinearGradientBrush back(Gdiplus::Point(0, 0), Gdiplus::Point(width, height),
                                          Gdiplus::Color(255, 30, 26, 44), Gdiplus::Color(255, 12, 12, 18));
        g.FillRectangle(&back, 0, 0, width, height);
        for (const auto& [at, shot] : placed)
            Shadow(g, at.x, at.y, shot.width, shot.height);
    }
    for (const auto& [at, shot] : placed)
        Blit(dc, at.x, at.y, shot);
    SelectObject(dc, old);
    SavePng(canvas, path);
    DeleteObject(canvas);
    DeleteDC(dc);
    ReleaseDC(nullptr, screen);
}

void SaveBanner(const std::wstring& path)
{
    const int width = 1280, height = 320;
    Gdiplus::Bitmap image(width, height, PixelFormat32bppARGB);
    Gdiplus::Graphics g(&image);
    g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
    g.SetTextRenderingHint(Gdiplus::TextRenderingHintAntiAliasGridFit);

    Gdiplus::LinearGradientBrush back(Gdiplus::Point(0, 0), Gdiplus::Point(width, height),
                                      Gdiplus::Color(255, 34, 28, 52), Gdiplus::Color(255, 12, 12, 18));
    g.FillRectangle(&back, 0, 0, width, height);

    // A frame strip along the bottom: one cell per frame, the current one lit.
    const int cells = 30, cellW = 26, gap = 8;
    int stripX = (width - (cells * cellW + (cells - 1) * gap)) / 2, stripY = 252;
    for (int i = 0; i < cells; ++i)
    {
        bool current = i == 19;
        bool past = i < 19;
        Gdiplus::Color color = current ? Gdiplus::Color(255, 255, 140, 40)
                               : past  ? Gdiplus::Color(140, 255, 140, 40)
                                       : Gdiplus::Color(60, 150, 150, 162);
        Gdiplus::SolidBrush brush(color);
        int h = current ? 34 : 22;
        g.FillRectangle(&brush, stripX + i * (cellW + gap), stripY + (34 - h) / 2, cellW, h);
    }

    Gdiplus::FontFamily family(L"Segoe UI");
    Gdiplus::Font title(&family, 76, Gdiplus::FontStyleBold, Gdiplus::UnitPixel);
    Gdiplus::Font tagline(&family, 28, Gdiplus::FontStyleRegular, Gdiplus::UnitPixel);
    Gdiplus::StringFormat center;
    center.SetAlignment(Gdiplus::StringAlignmentCenter);
    Gdiplus::SolidBrush white(Gdiplus::Color(255, 240, 240, 246));
    Gdiplus::SolidBrush orange(Gdiplus::Color(255, 255, 140, 40));
    Gdiplus::SolidBrush dim(Gdiplus::Color(255, 170, 170, 184));

    // "Rivals 2 " in white, "TAS Editor" in orange, centered together.
    const wchar_t* first = L"Rivals 2 ";
    const wchar_t* second = L"TAS Editor";
    Gdiplus::RectF a, b;
    Gdiplus::StringFormat typographic(Gdiplus::StringFormat::GenericTypographic());
    typographic.SetFormatFlags(typographic.GetFormatFlags() | Gdiplus::StringFormatFlagsMeasureTrailingSpaces);
    g.MeasureString(first, -1, &title, Gdiplus::PointF(0, 0), &typographic, &a);
    g.MeasureString(second, -1, &title, Gdiplus::PointF(0, 0), &typographic, &b);
    float x = (width - a.Width - b.Width) / 2;
    g.DrawString(first, -1, &title, Gdiplus::PointF(x, 62), &typographic, &white);
    g.DrawString(second, -1, &title, Gdiplus::PointF(x + a.Width, 62), &typographic, &orange);

    g.DrawString(L"Frame-perfect tool-assisted play for Rivals of Aether II", -1, &tagline,
                 Gdiplus::RectF(0, 168, static_cast<float>(width), 40), &center, &dim);

    CLSID png = PngEncoder();
    bool ok = image.Save(path.c_str(), &png, nullptr) == Gdiplus::Ok;
    wprintf(L"%s %ls\n", ok ? L"wrote" : L"FAILED", path.c_str());
}
}  // namespace

int wmain(int argc, wchar_t** argv)
{
    if (argc < 2)
        return 2;
    std::wstring out = argv[1];
    using namespace overlay;

    Gdiplus::GdiplusStartupInput startup;
    ULONG_PTR token = 0;
    Gdiplus::GdiplusStartup(&token, &startup, nullptr);

    // Classic: a branching TAS of 22 save states.
    struct Edge { int state, parent; bool onMovie; };
    const Edge edges[] = {
        { 1, 0, true },   { 2, 1, true },   { 3, 2, false },  { 4, 3, false },  { 5, 2, false },
        { 6, 2, true },   { 7, 6, true },   { 8, 7, true },   { 9, 8, false },  { 10, 9, false },
        { 11, 8, true },  { 12, 11, true }, { 13, 12, true }, { 14, 13, false }, { 15, 14, false },
        { 16, 13, false }, { 17, 13, true }, { 18, 17, true }, { 19, 18, true }, { 20, 19, false },
        { 21, 20, false }, { 22, 19, true },
    };
    int frames[23] = {};
    for (const Edge& e : edges)
    {
        frames[e.state] = (e.parent ? frames[e.parent] : 0) + 60 + e.state * 7;
        g_tree.push_back({ e.state - 1, e.parent - 1, frames[e.state], e.onMovie });
    }

    // Paused mid-match, player 1 holding an up-forward aerial with Attack.
    g_paused = true;
    g_gameAdvance = true;
    g_frame = kCurrentFrame;
    PlayerInput& p1 = g_players[0];
    p1.x = 90;
    p1.y = 64;
    p1.toggles = 1u << 1;  // Attack
    PutAxis(p1.live, kLeftX, 2);
    PutAxis(p1.live, kLeftY, -1);
    p1.liveBits = kActionBitsEnd;
    PlayerInput& p2 = g_players[1];
    p2.x = -127;
    p2.y = 0;
    p2.toggles = (1u << 4) | (1u << kFlickToggle);  // Shield + Flick: a roll
    p2.liveBits = kActionBitsEnd;

    // Default hotkeys: point hotkeys.ini's folder somewhere empty so the
    // user's own settings aren't read (or written).
    wchar_t temp[MAX_PATH];
    GetTempPathW(MAX_PATH, temp);
    std::wstring sandbox = std::wstring(temp) + L"Rivals2TasScreenshots";
    CreateDirectoryW(sandbox.c_str(), nullptr);
    SetEnvironmentVariableW(L"LOCALAPPDATA", sandbox.c_str());
    hotkeys::Load();

    timeline::Startup();
    g_scale = 1.5f;

    auto input = [](int index) {
        return [index](HWND window) {
            g_unit = Unit(g_panels[index]);
            PaintInput(window, index);
        };
    };
    Shot player1 = Render(kPlayer1Panel, 300, 398, input(0));
    Shot statesPanel = Render(kStatesPanel, 300, 316, [](HWND window) { PaintStates(window); });
    Shot branches = Render(kBranchesPanel, 360, 300, [](HWND window) { PaintBranches(window); });
    // Settings, partway through giving "Hitboxes on/off" a key.
    g_settingsOpen = true;
    hotkeys::StartCapture(hotkeys::kToggleHitboxes);
    Shot settings = Render(kSettingsPanel, 300, 436, [](HWND window) { PaintSettings(window); });
    hotkeys::CancelCapture();
    // The piano roll, with frames 147-152 selected (clicked like a user would:
    // a paint first lays it out).
    auto roll = [](HWND window) { PaintPianoRoll(window); };
    Shot pianoRoll = Render(kPianoRollPanel, 520, 560, roll);
    {
        float u = g_scale;
        int rows = (560 - 132 - 74) / 18, top = kCurrentFrame - rows / 3;
        auto rowY = [&](int frame) { return static_cast<int>((74 + (frame - top) * 18 + 9) * u); };
        pianoroll::MouseDown(static_cast<int>(40 * u), rowY(147), false, false, false);
        pianoroll::MouseDown(static_cast<int>(40 * u), rowY(152), false, false, true);
        DeleteObject(pianoRoll.bitmap);
        pianoRoll = Render(kPianoRollPanel, 520, 560, roll);
    }

    SavePng(player1.bitmap, out + L"\\player.png");
    SavePng(statesPanel.bitmap, out + L"\\states.png");
    SavePng(branches.bitmap, out + L"\\branches.png");
    SavePng(settings.bitmap, out + L"\\settings.png");
    SavePng(pianoRoll.bitmap, out + L"\\pianoroll.png");

    // The classic workflow: its project panel and the branch tree.
    g_workflow = project::Workflow::Classic;
    g_frame = 4231;
    Shot classicStates = Render(kStatesPanel, 300, 316, [](HWND window) { PaintStates(window); });
    Shot tree = Render(kBranchesPanel, 360, 430, [](HWND window) { PaintTimeline(window); });
    // Settings, switching that classic project to the piano roll.
    g_choosingMovie = true;
    Shot switching = Render(kSettingsPanel, 300, 436, [](HWND window) { PaintSettings(window); });
    g_choosingMovie = false;
    SavePng(classicStates.bitmap, out + L"\\states-classic.png");
    SavePng(tree.bitmap, out + L"\\timeline.png");
    SavePng(switching.bitmap, out + L"\\switch.png");
    g_workflow = project::Workflow::PianoRoll;
    g_frame = kCurrentFrame;

    // Every panel together, as F1 shows them.
    const int pad = 36, gap = 24;
    std::vector<std::pair<POINT, Shot>> placed;
    int x = pad;
    // Player 1 | project & branches over the branch list | the piano roll.
    placed.push_back({ { x, pad }, player1 });
    x += player1.width + gap;
    placed.push_back({ { x, pad }, statesPanel });
    placed.push_back({ { x, pad + statesPanel.height + gap }, branches });
    x += std::max(statesPanel.width, branches.width) + gap;
    placed.push_back({ { x, pad }, pianoRoll });
    x += pianoRoll.width + pad;
    int height = pad * 2 + std::max(pianoRoll.height, statesPanel.height + gap + branches.height);
    SaveComposite(out + L"\\overlay.png", placed, x, height);

    SaveBanner(out + L"\\banner.png");

    Gdiplus::GdiplusShutdown(token);
    return 0;
}
