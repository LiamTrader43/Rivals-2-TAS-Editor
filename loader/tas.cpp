// Rivals2TAS.exe: loads the TAS tool (Rivals2TAS.dll, next to this exe) into
// the running game and blocks online play. Nothing on disk is changed; it
// lasts until the game closes.
//
// Run it any time: before starting the game, at a menu, or mid-match (the
// tool catches up on a session that started before it loaded).
//
// Usage:
//   Rivals2TAS.exe            wait for the game, load the tool, exit
//   Rivals2TAS.exe --watch    keep running and load it into every launch
//   Rivals2TAS.exe --process <name.exe>   target another process (testing)

#include "remote.h"

#include <set>

namespace
{

const wchar_t kDllName[] = L"Rivals2TAS.dll";

std::wstring DllPath()
{
    wchar_t path[MAX_PATH];
    DWORD length = GetModuleFileNameW(nullptr, path, MAX_PATH);
    std::wstring folder(path, length);
    return folder.substr(0, folder.find_last_of(L"\\/") + 1) + kDllName;
}

// Loads the DLL into the process: a thread in the game calls LoadLibraryW
// on its path. kernel32 is at the same address in every process.
bool Inject(DWORD pid, const std::wstring& dll)
{
    HANDLE process = OpenProcess(PROCESS_CREATE_THREAD | PROCESS_VM_OPERATION | PROCESS_VM_READ |
                                     PROCESS_VM_WRITE | PROCESS_QUERY_INFORMATION,
                                 FALSE, pid);
    if (!process)
    {
        wprintf(L"  Can't open the game (error %lu).\n", GetLastError());
        return false;
    }
    const size_t bytes = (dll.size() + 1) * sizeof(wchar_t);
    void* remotePath = VirtualAllocEx(process, nullptr, bytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    bool ok = false;
    if (remotePath && WriteProcessMemory(process, remotePath, dll.c_str(), bytes, nullptr))
    {
        auto loadLibrary = reinterpret_cast<LPTHREAD_START_ROUTINE>(
            GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "LoadLibraryW"));
        HANDLE thread = CreateRemoteThread(process, nullptr, 0, loadLibrary, remotePath, 0, nullptr);
        if (!thread)
        {
            wprintf(L"  Couldn't start the loader thread in the game (error %lu).\n", GetLastError());
        }
        else
        {
            DWORD wait = WaitForSingleObject(thread, 30000);
            DWORD module = 0;  // low 32 bits of the HMODULE
            GetExitCodeThread(thread, &module);
            CloseHandle(thread);
            if (wait != WAIT_OBJECT_0)
            {
                wprintf(L"  The game didn't finish loading the tool in 30 seconds.\n");
                remotePath = nullptr;  // still in use; leave it
            }
            else
            {
                ok = module != 0 && remote::FindModule(pid, kDllName) != 0;
                if (!ok)
                    wprintf(L"  The game refused to load %ls.\n", kDllName);
            }
        }
    }
    else
    {
        wprintf(L"  Couldn't write to the game's memory (error %lu).\n", GetLastError());
    }
    if (remotePath)
        VirtualFreeEx(process, remotePath, 0, MEM_RELEASE);
    CloseHandle(process);
    return ok;
}

// Loads the tool into one game process.
bool Attach(DWORD pid, const std::wstring& dll)
{
    // A brand-new process can't load DLLs until kernel32 is in.
    while (!remote::FindModule(pid, L"kernel32.dll"))
    {
        if (!remote::IsAlive(pid))
        {
            wprintf(L"  The game closed.\n");
            return false;
        }
        Sleep(20);
    }

    if (remote::FindModule(pid, kDllName))
    {
        wprintf(L"  The TAS tool is already loaded.\n");
        return true;
    }
    if (!Inject(pid, dll))
        return false;
    wprintf(L"  TAS tool loaded.\n");
    return true;
}

}  // namespace

int wmain(int argc, wchar_t** argv)
{
    bool watch = false;
    for (int i = 1; i < argc; ++i)
    {
        if (wcscmp(argv[i], L"--watch") == 0)
            watch = true;
        else if (wcscmp(argv[i], L"--process") == 0 && i + 1 < argc)
            remote::g_processName = argv[++i];
        else
        {
            wprintf(L"Usage: Rivals2TAS.exe [--watch] [--process <name.exe>]\n");
            return 2;
        }
    }

    wprintf(L"Rivals 2 TAS tool: loads into the running game and blocks online play.\n"
            L"Nothing on disk is changed; it lasts until the game closes.\n\n");
    const std::wstring dll = DllPath();
    if (GetFileAttributesW(dll.c_str()) == INVALID_FILE_ATTRIBUTES)
    {
        wprintf(L"Can't find %ls (it goes next to Rivals2TAS.exe).\n", dll.c_str());
        remote::PauseIfOwnConsole();
        return 1;
    }

    std::set<DWORD> done;
    bool waitingShown = false;
    int exitCode = 1;
    for (;;)
    {
        for (DWORD pid : remote::FindProcesses())
        {
            if (done.count(pid))
                continue;
            done.insert(pid);
            wprintf(L"Found the game (process %lu).\n", pid);
            bool loaded = Attach(pid, dll);
            // The tool blocks online play itself; this confirms it, patches
            // it from here if the tool hasn't yet, and still blocks it if
            // the tool couldn't load.
            bool blocked = remote::BlockOnlineWhenReady(pid) == remote::Result::Done;
            if (!blocked)
                wprintf(L"Couldn't block online play. Don't go online in this session.\n");
            else if (loaded)
                wprintf(L"Ready. Online play is blocked for this game session.\n"
                        L"Default keys: Num9 frame advance, Num6 resume, Num7 new branch, Num8 load branch,\n"
                        L"Num4 read-only / read+write, F1 show/hide the overlay, F2 piano roll.\n"
                        L"Change them in the overlay's Settings panel.\n");
            else
                wprintf(L"The TAS tool isn't loaded, but online play is blocked for this game session.\n");
            exitCode = loaded && blocked ? 0 : 1;
            if (!watch)
            {
                remote::PauseIfOwnConsole();
                return exitCode;
            }
            waitingShown = false;
        }
        if (!waitingShown)
        {
            wprintf(watch ? L"Watching for the game (Ctrl+C to stop)...\n" : L"Waiting for the game to start...\n");
            waitingShown = true;
        }
        Sleep(250);
    }
}
