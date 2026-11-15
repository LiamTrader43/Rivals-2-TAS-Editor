// Helpers for working on the running game from outside it, shared by
// Rivals2Offline.exe and Rivals2TAS.exe.
#pragma once

#include <windows.h>
#include <tlhelp32.h>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace remote
{

inline const wchar_t* g_processName = L"Rivals2-Win64-Shipping.exe";

inline const wchar_t* const kSnapNetModules[] = { L"SnapNetCore.dll" };
inline const char kConnect[] = "snapnet_client_connect";
constexpr uint8_t kRet = 0xC3;

inline std::vector<DWORD> FindProcesses()
{
    std::vector<DWORD> found;
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE)
        return found;
    PROCESSENTRY32W entry{ sizeof(entry) };
    for (BOOL ok = Process32FirstW(snapshot, &entry); ok; ok = Process32NextW(snapshot, &entry))
        if (_wcsicmp(entry.szExeFile, g_processName) == 0)
            found.push_back(entry.th32ProcessID);
    CloseHandle(snapshot);
    return found;
}

// Base address of a module in another process, or 0 if it isn't loaded (or
// the process is too new to list its modules yet).
inline uintptr_t FindModule(DWORD pid, const wchar_t* name)
{
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, pid);
    if (snapshot == INVALID_HANDLE_VALUE)
        return 0;
    uintptr_t base = 0;
    MODULEENTRY32W entry{ sizeof(entry) };
    for (BOOL ok = Module32FirstW(snapshot, &entry); ok; ok = Module32NextW(snapshot, &entry))
        if (_wcsicmp(entry.szModule, name) == 0)
            base = reinterpret_cast<uintptr_t>(entry.modBaseAddr);
    CloseHandle(snapshot);
    return base;
}

inline bool IsAlive(DWORD pid)
{
    DWORD code = 0;
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    bool alive = process && GetExitCodeProcess(process, &code) && code == STILL_ACTIVE;
    if (process)
        CloseHandle(process);
    return alive;
}

inline bool Read(HANDLE process, uintptr_t address, void* out, size_t size)
{
    SIZE_T read = 0;
    return ReadProcessMemory(process, reinterpret_cast<LPCVOID>(address), out, size, &read) && read == size;
}

// Address of an exported function in a module loaded in another process,
// read from the module's export table in that process. 0 if it isn't
// exported, or is only forwarded to another DLL.
inline uintptr_t FindExport(HANDLE process, uintptr_t base, const char* function)
{
    IMAGE_DOS_HEADER dos;
    IMAGE_NT_HEADERS64 nt;
    if (!Read(process, base, &dos, sizeof(dos)) || dos.e_magic != IMAGE_DOS_SIGNATURE ||
        !Read(process, base + dos.e_lfanew, &nt, sizeof(nt)) || nt.Signature != IMAGE_NT_SIGNATURE)
        return 0;
    const IMAGE_DATA_DIRECTORY& dir = nt.OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT];
    IMAGE_EXPORT_DIRECTORY exports;
    if (!dir.VirtualAddress || !Read(process, base + dir.VirtualAddress, &exports, sizeof(exports)))
        return 0;
    std::vector<DWORD> names(exports.NumberOfNames), functions(exports.NumberOfFunctions);
    std::vector<WORD> ordinals(exports.NumberOfNames);
    if (!Read(process, base + exports.AddressOfNames, names.data(), names.size() * sizeof(DWORD)) ||
        !Read(process, base + exports.AddressOfNameOrdinals, ordinals.data(), ordinals.size() * sizeof(WORD)) ||
        !Read(process, base + exports.AddressOfFunctions, functions.data(), functions.size() * sizeof(DWORD)))
        return 0;
    const size_t length = strlen(function) + 1;
    for (size_t i = 0; i < names.size(); ++i)
    {
        char name[64] = {};
        if (!Read(process, base + names[i], name, length) || memcmp(name, function, length) != 0)
            continue;
        if (ordinals[i] >= functions.size())
            return 0;
        DWORD rva = functions[ordinals[i]];
        bool forwarded = rva >= dir.VirtualAddress && rva < dir.VirtualAddress + dir.Size;
        return forwarded ? 0 : base + rva;
    }
    return 0;
}

inline bool WriteCode(HANDLE process, uintptr_t address, uint8_t byte)
{
    DWORD old = 0;
    if (!VirtualProtectEx(process, reinterpret_cast<LPVOID>(address), 1, PAGE_EXECUTE_READWRITE, &old))
        return false;
    SIZE_T written = 0;
    BOOL ok = WriteProcessMemory(process, reinterpret_cast<LPVOID>(address), &byte, 1, &written);
    VirtualProtectEx(process, reinterpret_cast<LPVOID>(address), 1, old, &old);
    FlushInstructionCache(process, reinterpret_cast<LPCVOID>(address), 1);
    uint8_t check = 0;
    return ok && written == 1 && Read(process, address, &check, 1) && check == byte;
}

enum class Result
{
    Done,
    NotLoadedYet,  // what's needed isn't loaded in the game yet
    Failed,
};

// Turns snapnet_client_connect into `ret` in every SnapNet module the
// process has loaded. Online matches connect through it; local matches use
// snapnet_client_connect_loopback, which is left alone.
inline Result BlockOnline(DWORD pid)
{
    HANDLE process = OpenProcess(PROCESS_VM_OPERATION | PROCESS_VM_READ | PROCESS_VM_WRITE |
                                     PROCESS_QUERY_LIMITED_INFORMATION,
                                 FALSE, pid);
    if (!process)
    {
        wprintf(L"  Can't open the game (process %lu, error %lu).\n", pid, GetLastError());
        return Result::Failed;
    }
    int found = 0, patched = 0;
    for (const wchar_t* module : kSnapNetModules)
    {
        uintptr_t base = FindModule(pid, module);
        if (!base)
            continue;
        uintptr_t function = FindExport(process, base, kConnect);
        if (!function)
            continue;
        ++found;
        uint8_t first = 0;
        Read(process, function, &first, 1);
        if (first == kRet)
        {
            wprintf(L"  %ls: online connect blocked.\n", module);
            ++patched;
        }
        else if (WriteCode(process, function, kRet))
        {
            wprintf(L"  %ls: online connect blocked.\n", module);
            ++patched;
        }
        else
        {
            wprintf(L"  %ls: couldn't patch (error %lu).\n", module, GetLastError());
        }
    }
    CloseHandle(process);
    if (found == 0)
        return Result::NotLoadedYet;
    return patched == found ? Result::Done : Result::Failed;
}

// Waits (as long as the game is running) for SnapNet to load, then blocks
// online play.
inline Result BlockOnlineWhenReady(DWORD pid)
{
    for (int attempt = 0;; ++attempt)
    {
        Result result = BlockOnline(pid);
        if (result != Result::NotLoadedYet)
            return result;
        if (!IsAlive(pid))
        {
            wprintf(L"  The game closed.\n");
            return Result::Failed;
        }
        if (attempt == 40)
            wprintf(L"  Waiting for the game to load its netcode...\n");
        Sleep(50);
    }
}

// Keeps the window open when started by double-click (its own console, and
// not redirected by a script).
inline void PauseIfOwnConsole()
{
    DWORD processes[2];
    bool console = GetFileType(GetStdHandle(STD_OUTPUT_HANDLE)) == FILE_TYPE_CHAR &&
                   GetFileType(GetStdHandle(STD_INPUT_HANDLE)) == FILE_TYPE_CHAR;
    if (console && GetConsoleProcessList(processes, 2) == 1)
    {
        wprintf(L"\nPress Enter to close.");
        getchar();
    }
}

}  // namespace remote
