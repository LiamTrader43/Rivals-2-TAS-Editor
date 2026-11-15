// Injected build: Rivals2TAS.dll, loaded into the running game by
// Rivals2TAS.exe. No game files change.
//
// The game delay-loads SnapNetCore.dll: each call goes through a pointer
// slot in the exe's delay-load import table (in writable .data). Pointing
// the slots of the hooked functions (hooks.inc) at the hooks catches every
// call to them. It works whether or not SnapNet has loaded yet: an
// unresolved slot holds a stub that would load the DLL and resolve it, and
// the hook does the same through GetProcAddress instead.
//
// A thread re-checks the slots every 100 ms in case the game's delay-load
// code resolves one after it was hooked, and once SnapNet is loaded it also
// turns snapnet_client_connect itself into `ret`, so no caller can reach the
// online connect.

#include "shared.h"

#include <cstring>
#include <string>
#include <vector>

namespace
{

const wchar_t kSnapNet[] = L"SnapNetCore.dll";

struct Slot
{
    void** address;
    void* hook;
};

std::vector<Slot> g_slots;

// Slots of the hooked functions in one import name table / address table
// pair (normal and delay-load imports have the same thunk layout).
void CollectSlots(uintptr_t base, const IMAGE_THUNK_DATA64* names, void** addresses)
{
    for (size_t i = 0; names[i].u1.AddressOfData; ++i)
    {
        if (IMAGE_SNAP_BY_ORDINAL64(names[i].u1.Ordinal))
            continue;
        auto byName = reinterpret_cast<const IMAGE_IMPORT_BY_NAME*>(base + names[i].u1.AddressOfData);
        for (size_t h = 0; h < kTasHookCount; ++h)
            if (strcmp(byName->Name, kTasHooks[h].name) == 0)
                g_slots.push_back({ addresses + i, kTasHooks[h].function });
    }
}

// Finds the game exe's import slots for the hooked SnapNet functions: the
// delay-load table (how the game imports SnapNet today), or the normal
// import table should a game update link it normally.
void FindSlots()
{
    auto base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
    auto dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    auto nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
    const IMAGE_DATA_DIRECTORY* dirs = nt->OptionalHeader.DataDirectory;

    const IMAGE_DATA_DIRECTORY& delay = dirs[IMAGE_DIRECTORY_ENTRY_DELAY_IMPORT];
    if (delay.VirtualAddress)
    {
        for (auto d = reinterpret_cast<const IMAGE_DELAYLOAD_DESCRIPTOR*>(base + delay.VirtualAddress); d->DllNameRVA;
             ++d)
        {
            // Attributes bit 0: the fields are RVAs (always, for 64-bit).
            if (!(d->Attributes.RvaBased) ||
                _stricmp(reinterpret_cast<const char*>(base + d->DllNameRVA), "SnapNetCore.dll") != 0)
                continue;
            CollectSlots(base, reinterpret_cast<const IMAGE_THUNK_DATA64*>(base + d->ImportNameTableRVA),
                         reinterpret_cast<void**>(base + d->ImportAddressTableRVA));
        }
    }

    const IMAGE_DATA_DIRECTORY& normal = dirs[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (normal.VirtualAddress)
    {
        for (auto d = reinterpret_cast<const IMAGE_IMPORT_DESCRIPTOR*>(base + normal.VirtualAddress); d->Name; ++d)
        {
            if (_stricmp(reinterpret_cast<const char*>(base + d->Name), "SnapNetCore.dll") != 0 ||
                !d->OriginalFirstThunk)
                continue;
            CollectSlots(base, reinterpret_cast<const IMAGE_THUNK_DATA64*>(base + d->OriginalFirstThunk),
                         reinterpret_cast<void**>(base + d->FirstThunk));
        }
    }
}

// Points a slot at its hook. Normal import tables are read-only after load.
bool WriteSlot(const Slot& slot)
{
    DWORD old = 0;
    bool unprotected = VirtualProtect(slot.address, sizeof(void*), PAGE_READWRITE, &old) != 0;
    InterlockedExchangePointer(slot.address, slot.hook);
    if (unprotected)
        VirtualProtect(slot.address, sizeof(void*), old, &old);
    return *slot.address == slot.hook;
}

// snapnet_client_connect returns void, so `ret` as its first instruction
// makes every call a no-op.
void BlockConnect(HMODULE snapnet)
{
    auto code = reinterpret_cast<uint8_t*>(GetProcAddress(snapnet, "snapnet_client_connect"));
    if (!code)
    {
        TasLog("online block: snapnet_client_connect isn't exported; only the hook blocks it");
        return;
    }
    if (*code == 0xC3)
        return;
    DWORD old = 0;
    if (!VirtualProtect(code, 1, PAGE_EXECUTE_READWRITE, &old))
    {
        TasLog("online block: couldn't patch snapnet_client_connect (error %lu); only the hook blocks it",
               GetLastError());
        return;
    }
    *code = 0xC3;
    VirtualProtect(code, 1, old, &old);
    FlushInstructionCache(GetCurrentProcess(), code, 1);
    TasLog("online block: snapnet_client_connect patched to return immediately");
}

DWORD WINAPI HookThread(LPVOID)
{
    FindSlots();
    if (g_slots.empty())
    {
        TasLog("ERROR: the game doesn't import SnapNet functions the tool hooks; nothing is hooked");
        return 0;
    }
    int hooked = 0;
    for (const Slot& slot : g_slots)
        hooked += WriteSlot(slot) ? 1 : 0;
    TasLog("hooked %d of %d SnapNet functions in the game's import table (%zu slots)", hooked,
           static_cast<int>(kTasHookCount), g_slots.size());
    if (g_slots.size() < kTasHookCount)
    {
        for (size_t h = 0; h < kTasHookCount; ++h)
        {
            bool found = false;
            for (const Slot& slot : g_slots)
                found = found || slot.hook == kTasHooks[h].function;
            if (!found)
                TasLog("  not imported by the game: %s", kTasHooks[h].name);
        }
    }

    bool blocked = false;
    for (;;)
    {
        for (const Slot& slot : g_slots)
        {
            if (*slot.address != slot.hook)
            {
                WriteSlot(slot);
                TasLog("re-hooked an import slot the game had resolved (%p)", static_cast<void*>(slot.address));
            }
        }
        if (!blocked)
        {
            if (HMODULE snapnet = GetModuleHandleW(kSnapNet))
            {
                BlockConnect(snapnet);
                blocked = true;
            }
        }
        Sleep(100);
    }
}

}  // namespace

const wchar_t* TasRealModuleName()
{
    return kSnapNet;
}

const char* TasBuildName()
{
    return "injected";
}

bool TasAttach(HINSTANCE self)
{
    // The hooks live in this DLL, so it must never unload.
    HMODULE pinned = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                       reinterpret_cast<LPCWSTR>(self), &pinned);
    // Runs once DllMain returns and the loader lock is released.
    if (HANDLE thread = CreateThread(nullptr, 0, HookThread, nullptr, 0, nullptr))
        CloseHandle(thread);
    return true;
}
