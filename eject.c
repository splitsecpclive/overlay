/*
 * eject.exe <pid> [module]
 *
 * Unloads overlay DLLs from a running 32-bit process by calling
 * FreeLibrary in it, so a rebuilt overlay can be injected again
 * without restarting the game. With no module argument it unloads
 * whichever of overlay.dll (dev injection), dinput8.dll (the
 * installed release copy) and splitsecpclive-overlay.asi are loaded:
 * ejecting the release copy is how a dev build takes over from one
 * kept next to the game (the release build's detach cleans up and
 * releases its instance mutex, like the dev build's).
 */
#include <windows.h>
#include <tlhelp32.h>
#include <stdio.h>
#include <stdlib.h>

int main(int argc, char **argv) {
    if (argc < 2) {
        fprintf(stderr, "usage: eject.exe <pid> [module]\n");
        return 2;
    }
    DWORD pid = (DWORD)strtoul(argv[1], NULL, 10);
    static const char *const candidates[] = {"overlay.dll", "dinput8.dll", "splitsecpclive-overlay.asi"};
    const char *names[3];
    int count;
    if (argc >= 3) {
        names[0] = argv[2];
        count = 1;
    } else {
        for (int i = 0; i < 3; i++) names[i] = candidates[i];
        count = 3;
    }

    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, pid);
    if (snap == INVALID_HANDLE_VALUE) {
        fprintf(stderr, "could not list modules of %lu: %lu\n", (unsigned long)pid,
                (unsigned long)GetLastError());
        return 1;
    }
    HMODULE bases[3] = {NULL, NULL, NULL};
    MODULEENTRY32 entry;
    entry.dwSize = sizeof entry;
    for (BOOL more = Module32First(snap, &entry); more; more = Module32Next(snap, &entry))
        for (int i = 0; i < count; i++)
            if (!bases[i] && _stricmp(entry.szModule, names[i]) == 0) bases[i] = entry.hModule;
    CloseHandle(snap);
    int found = 0;
    for (int i = 0; i < count; i++) found += bases[i] != NULL;
    if (!found) {
        fprintf(stderr, "%s is not loaded in %lu\n", count == 1 ? names[0] : "no overlay module", (unsigned long)pid);
        return 1;
    }

    HANDLE process = OpenProcess(PROCESS_CREATE_THREAD | PROCESS_QUERY_INFORMATION |
                                     PROCESS_VM_OPERATION | PROCESS_VM_WRITE | PROCESS_VM_READ,
                                 FALSE, pid);
    if (!process) {
        fprintf(stderr, "OpenProcess failed: %lu\n", (unsigned long)GetLastError());
        return 1;
    }
    LPTHREAD_START_ROUTINE free_library =
        (LPTHREAD_START_ROUTINE)GetProcAddress(GetModuleHandleA("kernel32.dll"), "FreeLibrary");
    int ok = 0;
    for (int i = 0; i < count; i++) {
        if (!bases[i]) continue;
        HANDLE thread = CreateRemoteThread(process, NULL, 0, free_library, bases[i], 0, NULL);
        if (!thread) {
            fprintf(stderr, "CreateRemoteThread failed: %lu\n", (unsigned long)GetLastError());
            continue;
        }
        WaitForSingleObject(thread, 15000);
        DWORD freed = 0;
        GetExitCodeThread(thread, &freed);
        CloseHandle(thread);
        printf("%s %s in pid %lu\n", names[i], freed ? "unloaded" : "NOT unloaded", (unsigned long)pid);
        ok += freed != 0;
    }
    CloseHandle(process);
    return ok ? 0 : 1;
}
