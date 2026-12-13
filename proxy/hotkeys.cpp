// Customizable hotkeys (hotkeys.h).

#include "hotkeys.h"

#include <windows.h>

#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cctype>
#include <cstring>
#include <string>

namespace hotkeys
{
namespace
{

struct ActionInfo
{
    const char* name;   // in hotkeys.ini
    const char* label;  // in the Settings panel
    Binding defaults;
};

const ActionInfo kActions[kActionCount] = {
    { "frame_advance", "Pause / step", { VK_NUMPAD9, 0 } },
    { "resume", "Resume", { VK_NUMPAD6, 0 } },
    { "save_state", "New state/branch", { VK_NUMPAD7, 0 } },
    { "load_state", "Load state/branch", { VK_NUMPAD8, 0 } },
    { "previous_state", "Select previous", { VK_NUMPAD1, 0 } },
    { "next_state", "Select next", { VK_NUMPAD3, 0 } },
    { "toggle_mode", "Read-only on/off", { VK_NUMPAD4, 0 } },
    { "toggle_overlay", "Show/hide panels", { VK_F1, 0 } },
    { "toggle_hitboxes", "Hitboxes on/off", { 0, 0 } },
    { "toggle_piano_roll", "Piano roll", { VK_F2, 0 } },
};

// key | mods << 16
std::atomic<int> g_bindings[kActionCount];
std::atomic<int> g_capture{ -1 };
bool g_captureArmed = false;  // the hotkey thread has taken its snapshot
bool g_wasDown[256] = {};

SRWLOCK g_messageLock = SRWLOCK_INIT;
char g_message[160] = "";

int Pack(Binding b)
{
    return (b.key & 0xffff) | (b.mods << 16);
}

Binding Unpack(int v)
{
    return { v & 0xffff, (v >> 16) & 7 };
}

void SetMessage(const char* format, ...)
{
    char text[160];
    va_list args;
    va_start(args, format);
    vsnprintf(text, sizeof(text), format, args);
    va_end(args);
    AcquireSRWLockExclusive(&g_messageLock);
    strcpy_s(g_message, text);
    ReleaseSRWLockExclusive(&g_messageLock);
}

std::wstring Path()
{
    wchar_t base[MAX_PATH] = L"";
    GetEnvironmentVariableW(L"LOCALAPPDATA", base, MAX_PATH);
    std::wstring folder = std::wstring(base) + L"\\Rivals2TAS";
    CreateDirectoryW(folder.c_str(), nullptr);
    return folder + L"\\hotkeys.ini";
}

void Save()
{
    FILE* file = nullptr;
    if (_wfopen_s(&file, Path().c_str(), L"w") != 0 || !file)
        return;
    fprintf(file, "# Rivals 2 TAS hotkeys: action virtual-key-code modifiers (1 Ctrl, 2 Shift, 4 Alt)\n");
    for (int i = 0; i < kActionCount; ++i)
    {
        Binding b = Unpack(g_bindings[i]);
        char name[48];
        Describe(b, name, sizeof(name));
        fprintf(file, "%s %d %d  # %s\n", kActions[i].name, b.key, b.mods, name);
    }
    fclose(file);
}

bool IsModifierKey(int vk)
{
    return vk == VK_SHIFT || vk == VK_CONTROL || vk == VK_MENU || (vk >= VK_LSHIFT && vk <= VK_RMENU) ||
           vk == VK_LWIN || vk == VK_RWIN;
}

bool IsMouseButton(int vk)
{
    return vk == VK_LBUTTON || vk == VK_RBUTTON || vk == VK_MBUTTON || vk == VK_XBUTTON1 || vk == VK_XBUTTON2 ||
           vk == VK_CANCEL;
}

bool KeyDown(int vk)
{
    return (GetAsyncKeyState(vk) & 0x8000) != 0;
}

void KeyName(int vk, char* out, size_t size)
{
    if (vk >= VK_NUMPAD0 && vk <= VK_NUMPAD9)
    {
        snprintf(out, size, "Num%d", vk - VK_NUMPAD0);
        return;
    }
    if (vk >= VK_F1 && vk <= VK_F24)
    {
        snprintf(out, size, "F%d", vk - VK_F1 + 1);
        return;
    }
    switch (vk)
    {
    case VK_MULTIPLY: snprintf(out, size, "Num*"); return;
    case VK_ADD: snprintf(out, size, "Num+"); return;
    case VK_SUBTRACT: snprintf(out, size, "Num-"); return;
    case VK_DECIMAL: snprintf(out, size, "Num."); return;
    case VK_DIVIDE: snprintf(out, size, "Num/"); return;
    case VK_SPACE: snprintf(out, size, "Space"); return;
    }
    UINT scan = MapVirtualKeyA(static_cast<UINT>(vk), MAPVK_VK_TO_VSC);
    switch (vk)
    {
    case VK_INSERT: case VK_DELETE: case VK_HOME: case VK_END: case VK_PRIOR: case VK_NEXT:
    case VK_LEFT: case VK_RIGHT: case VK_UP: case VK_DOWN: case VK_NUMLOCK:
        scan |= 0x100;  // the extended (non-numpad) key
        break;
    }
    char name[64] = "";
    if (scan && GetKeyNameTextA(static_cast<LONG>(scan << 16), name, sizeof(name)) > 0)
    {
        // "A" rather than "a"; names like "Page Up" are left alone.
        if (name[0] && !name[1])
            name[0] = static_cast<char>(toupper(static_cast<unsigned char>(name[0])));
        snprintf(out, size, "%s", name);
    }
    else
        snprintf(out, size, "Key %d", vk);
}

}  // namespace

void Load()
{
    for (int i = 0; i < kActionCount; ++i)
        g_bindings[i] = Pack(kActions[i].defaults);
    FILE* file = nullptr;
    if (_wfopen_s(&file, Path().c_str(), L"r") != 0 || !file)
        return;
    char line[256];
    while (fgets(line, sizeof(line), file))
    {
        char name[48];
        int key = 0, mods = 0;
        if (line[0] == '#' ||
            sscanf_s(line, "%47s %d %d", name, static_cast<unsigned>(sizeof(name)), &key, &mods) != 3)
            continue;
        if (key < 0 || key > 0xfe || IsMouseButton(key) || IsModifierKey(key) || mods < 0 || mods > 7)
            continue;
        for (int i = 0; i < kActionCount; ++i)
            if (strcmp(name, kActions[i].name) == 0)
                g_bindings[i] = Pack({ key, mods });
    }
    fclose(file);
    // The panels must always have a way to be shown.
    if (Unpack(g_bindings[kToggleOverlay]).key == 0)
        g_bindings[kToggleOverlay] = Pack(kActions[kToggleOverlay].defaults);
}

const char* Label(Action action)
{
    return action >= 0 && action < kActionCount ? kActions[action].label : "";
}

Binding Get(Action action)
{
    return action >= 0 && action < kActionCount ? Unpack(g_bindings[action]) : Binding{};
}

void Set(Action action, Binding binding)
{
    if (action < 0 || action >= kActionCount)
        return;
    char key[48];
    Describe(binding, key, sizeof(key));
    const char* movedFrom = nullptr;
    for (int i = 0; i < kActionCount; ++i)
    {
        Binding other = Unpack(g_bindings[i]);
        if (i != action && binding.key && other.key == binding.key && other.mods == binding.mods)
        {
            if (i == kToggleOverlay)
            {
                SetMessage("%s is Show/hide panels; pick another key", key);
                return;
            }
            g_bindings[i] = Pack({});
            movedFrom = kActions[i].label;
        }
    }
    g_bindings[action] = Pack(binding);
    Save();
    if (movedFrom)
        SetMessage("%s moved here from %s", key, movedFrom);
    else
        SetMessage("%s: %s", kActions[action].label, key);
}

void Clear(Action action)
{
    if (action == kToggleOverlay)
    {
        SetMessage("Show/hide panels always needs a key");
        return;
    }
    if (action < 0 || action >= kActionCount)
        return;
    g_bindings[action] = Pack({});
    Save();
    SetMessage("%s: no key", kActions[action].label);
}

void ResetDefaults()
{
    CancelCapture();
    for (int i = 0; i < kActionCount; ++i)
        g_bindings[i] = Pack(kActions[i].defaults);
    Save();
    SetMessage("Hotkeys reset to the defaults");
}

void Describe(Binding binding, char* out, size_t size)
{
    if (!binding.key)
    {
        snprintf(out, size, "(none)");
        return;
    }
    char key[64];
    KeyName(binding.key, key, sizeof(key));
    snprintf(out, size, "%s%s%s%s", binding.mods & kCtrl ? "Ctrl+" : "", binding.mods & kShift ? "Shift+" : "",
             binding.mods & kAlt ? "Alt+" : "", key);
}

void DescribeAction(Action action, char* out, size_t size)
{
    Describe(Get(action), out, size);
}

void StartCapture(Action action)
{
    if (action < 0 || action >= kActionCount)
        return;
    g_captureArmed = false;
    g_capture = action;
    SetMessage("Press a key for %s", kActions[action].label);
}

int Capturing()
{
    return g_capture;
}

void CancelCapture()
{
    int was = g_capture.exchange(-1);
    if (was >= 0)
        SetMessage("Kept %s's key", kActions[was].label);
}

bool PollCapture()
{
    int action = g_capture;
    if (action < 0)
        return false;
    if (!g_captureArmed)
    {
        // Keys already held when the capture started don't count.
        for (int vk = 1; vk < 256; ++vk)
            g_wasDown[vk] = KeyDown(vk);
        g_captureArmed = true;
        return true;
    }
    for (int vk = 1; vk < 256; ++vk)
    {
        bool down = KeyDown(vk);
        bool pressed = down && !g_wasDown[vk];
        g_wasDown[vk] = down;
        if (!pressed || IsModifierKey(vk) || IsMouseButton(vk))
            continue;
        if (vk == VK_ESCAPE)
        {
            CancelCapture();
            return true;
        }
        int expected = action;
        if (g_capture.compare_exchange_strong(expected, -1))
            Set(static_cast<Action>(action), { vk, CurrentModifiers() });
        return true;
    }
    return true;
}

int CurrentModifiers()
{
    return (KeyDown(VK_CONTROL) ? kCtrl : 0) | (KeyDown(VK_SHIFT) ? kShift : 0) | (KeyDown(VK_MENU) ? kAlt : 0);
}

void LastMessage(char* out, size_t size)
{
    AcquireSRWLockShared(&g_messageLock);
    strcpy_s(out, size, g_message);
    ReleaseSRWLockShared(&g_messageLock);
}

}  // namespace hotkeys
