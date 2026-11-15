// Rivals2Offline.exe: blocks online play in a running Rivals 2 by patching
// SnapNet in the game's memory. Nothing on disk is changed; the patch lasts
// until the game closes. (Rivals2TAS.exe does this too, along with loading
// the TAS tool.)
//
// Usage:
//   Rivals2Offline.exe            wait for the game, patch it, exit
//   Rivals2Offline.exe --watch    keep running and patch every game launch
//   Rivals2Offline.exe --process <name.exe>   target another process (testing)

#include "remote.h"

#include <set>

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
            wprintf(L"Usage: Rivals2Offline.exe [--watch] [--process <name.exe>]\n");
            return 2;
        }
    }

    wprintf(L"Rivals 2 offline mode: blocks online play in the running game.\n"
            L"Nothing on disk is changed; it lasts until the game closes.\n\n");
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
            if (remote::BlockOnlineWhenReady(pid) == remote::Result::Done)
            {
                wprintf(L"Online play is blocked for this game session.\n");
                exitCode = 0;
            }
            else
            {
                wprintf(L"Couldn't block online play. Don't go online in this session.\n");
                exitCode = 1;
            }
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
