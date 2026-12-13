/*
 * eject.exe <pid> [module] [inject.dll]
 *
 * Unloads overlay DLLs from a running 32-bit process by calling
 * FreeLibrary in it, so a rebuilt overlay can be injected again
 * without restarting the game. With no module argument it unloads
 * whichever of overlay.dll (dev injection), dinput8.dll (the
 * installed release copy) and splitsecpclive-overlay.asi are loaded:
 * ejecting the release copy is how a dev build takes over from one
 * kept next to the game (the release build's detach cleans up and
 * releases its instance mutex, like the dev build's).
 *
 * The release copy is LoadLibrary'd by name again and again by
 * something in the game process, and its loader refcount never sits
 * at zero long enough for a remote-thread-per-call FreeLibrary loop
 * (20,000 tries) - or even an in-process drain loop racing the
 * reloader - to unload it. So eject's fast path, in order:
 *
 *   1. rename the module file to <name>.eject-hidden, so by-name
 *      loads fall through to the system copy instead of ours;
 *   2. start drain.dll's DrainThread in the target (a tight
 *      in-process FreeLibrary loop, see drain.c);
 *   3. optionally LoadLibrary the [inject.dll] argument (the dev
 *      overlay) as soon as the module is gone, while its file is
 *      still hidden so the release copy cannot reload and draw
 *      alongside it.
 *
 * Suspending the other threads for the drain was tried and
 * abandoned: a suspended thread holding the loader lock deadlocks
 * the drain (and freezes the game for the whole timeout).
 *
 * With an inject.dll argument the renamed file stays renamed while
 * the injected copy runs (restore the name to go back to the
 * release copy); without one the name is restored after the drain.
 * The remote-thread loop remains as a fallback.
 */
#include <windows.h>
#include <tlhelp32.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int module_still_loaded(DWORD pid, HMODULE base, const char *name) {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, pid);
    MODULEENTRY32 entry;
    int found = 0;
    if (snap == INVALID_HANDLE_VALUE) return 0;
    entry.dwSize = sizeof entry;
    for (BOOL more = Module32First(snap, &entry); more; more = Module32Next(snap, &entry))
        if (entry.hModule == base && !_stricmp(entry.szModule, name)) found = 1;
    CloseHandle(snap);
    return found;
}

/* LoadLibraryA(path) on a remote thread in the target; returns the
   remote base (the thread exit code) or 0. */
static DWORD remote_load_library(HANDLE process, const char *path) {
    LPVOID remote_path = VirtualAllocEx(process, NULL, strlen(path) + 1,
                                        MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    DWORD base = 0;
    if (!remote_path) return 0;
    if (WriteProcessMemory(process, remote_path, path, strlen(path) + 1, NULL)) {
        LPTHREAD_START_ROUTINE load_library =
            (LPTHREAD_START_ROUTINE)GetProcAddress(GetModuleHandleA("kernel32.dll"), "LoadLibraryA");
        HANDLE th = CreateRemoteThread(process, NULL, 0, load_library, remote_path, 0, NULL);
        if (th) {
            WaitForSingleObject(th, 15000);
            GetExitCodeThread(th, &base);
            CloseHandle(th);
        }
    }
    VirtualFreeEx(process, remote_path, 0, MEM_RELEASE);
    return base;
}

/* Rename path to path.eject-hidden (the name by-name loads look for
   is then gone). Returns nonzero on success. */
static int hide_file(const char *path, char *hidden, size_t size) {
    _snprintf(hidden, size, "%s.eject-hidden", path);
    if (!MoveFileA(path, hidden)) {
        DeleteFileA(hidden);
        if (!MoveFileA(path, hidden)) return 0;
    }
    return 1;
}

int main(int argc, char **argv) {
    DWORD pid;
    static const char *const candidates[] = {"overlay.dll", "dinput8.dll", "splitsecpclive-overlay.asi"};
    const char *names[3];
    const char *inject_path = NULL;
    int count, i;

    if (argc < 2) {
        fprintf(stderr, "usage: eject.exe <pid> [module] [inject.dll]\n");
        return 2;
    }
    pid = (DWORD)strtoul(argv[1], NULL, 10);
    if (argc >= 3) {
        names[0] = argv[2];
        count = 1;
    } else {
        for (i = 0; i < 3; i++) names[i] = candidates[i];
        count = 3;
    }
    if (argc >= 4) inject_path = argv[3];

    {
        HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, pid);
        MODULEENTRY32 entry;
        HMODULE bases[3] = {NULL, NULL, NULL};
        char paths[3][MAX_PATH];
        HANDLE process;
        LPTHREAD_START_ROUTINE free_library;
        LPTHREAD_START_ROUTINE drain = NULL;
        HMODULE drain_local = NULL;
        DWORD drain_rbase = 0;
        int drain_done = 1;
        int found = 0;
        int ok = 0;

        if (snap == INVALID_HANDLE_VALUE) {
            fprintf(stderr, "could not list modules of %lu: %lu\n", (unsigned long)pid,
                    (unsigned long)GetLastError());
            return 1;
        }
        entry.dwSize = sizeof entry;
        for (BOOL more = Module32First(snap, &entry); more; more = Module32Next(snap, &entry))
            for (i = 0; i < count; i++) {
                if (bases[i] || _stricmp(entry.szModule, names[i])) continue;
                /* Two dinput8.dlls are loaded: ours next to the game and the
                   system's, which the proxy loads by absolute path and which
                   the snapshot lists first. Never eject the system copy. */
                if (!_stricmp(names[i], "dinput8.dll") &&
                    (strstr(entry.szExePath, "\\System32\\") || strstr(entry.szExePath, "\\SysWOW64\\") ||
                     strstr(entry.szExePath, "\\system32\\") || strstr(entry.szExePath, "\\syswow64\\")))
                    continue;
                bases[i] = entry.hModule;
                strncpy(paths[i], entry.szExePath, MAX_PATH - 1);
                paths[i][MAX_PATH - 1] = 0;
                printf("%s at %p (%s)\n", names[i], (void *)bases[i], entry.szExePath);
            }
        CloseHandle(snap);
        for (i = 0; i < count; i++) found += bases[i] != NULL;
        if (!found) {
            fprintf(stderr, "%s is not loaded in %lu\n", count == 1 ? names[0] : "no overlay module",
                    (unsigned long)pid);
            return 1;
        }

        process = OpenProcess(PROCESS_CREATE_THREAD | PROCESS_QUERY_INFORMATION |
                                  PROCESS_VM_OPERATION | PROCESS_VM_WRITE | PROCESS_VM_READ,
                              FALSE, pid);
        if (!process) {
            fprintf(stderr, "OpenProcess failed: %lu\n", (unsigned long)GetLastError());
            return 1;
        }
        free_library = (LPTHREAD_START_ROUTINE)GetProcAddress(GetModuleHandleA("kernel32.dll"), "FreeLibrary");

        /* Drainer setup (best effort; the loop below is the fallback). */
        {
            char drain_path[MAX_PATH];
            FARPROC proc = NULL;
            GetModuleFileNameA(NULL, drain_path, sizeof drain_path);
            {
                char *slash = strrchr(drain_path, '\\');
                if (slash) strcpy(slash + 1, "drain.dll");
            }
            drain_local = LoadLibraryA(drain_path);
            if (drain_local) {
                proc = GetProcAddress(drain_local, "_DrainThread@4"); /* stdcall decoration */
                if (!proc) proc = GetProcAddress(drain_local, "DrainThread");
            }
            if (proc) {
                drain_rbase = remote_load_library(process, drain_path);
                if (drain_rbase)
                    drain = (LPTHREAD_START_ROUTINE)(DWORD_PTR)(drain_rbase +
                                ((DWORD_PTR)proc - (DWORD_PTR)drain_local));
            }
            fprintf(stderr, "eject: drain local=%p proc=%p remote=0x%08lx\n",
                    (void *)drain_local, (void *)proc, (unsigned long)drain_rbase);
        }

        for (i = 0; i < count; i++) {
            int tries = 0, gone = 0, freed = 0, drained = 0;
            char hidden[MAX_PATH];
            int hidden_done = 0;
            if (!bases[i]) continue;

            if (drain && _stricmp(names[i], "drain.dll")) {
                HANDLE th;
                hidden_done = hide_file(paths[i], hidden, sizeof hidden);
                th = CreateRemoteThread(process, NULL, 0, drain, bases[i], 0, NULL);
                if (th) {
                    DWORD dwait = WaitForSingleObject(th, 180000);
                    DWORD dcode = 0;
                    GetExitCodeThread(th, &dcode);
                    drained = 1;
                    gone = !module_still_loaded(pid, bases[i], names[i]);
                    fprintf(stderr, "eject: drain wait=%lu exit=0x%08lx gone=%d\n",
                            (unsigned long)dwait, (unsigned long)dcode, gone);
                    if (dwait != WAIT_OBJECT_0) drain_done = 0;
                    if (gone && inject_path) {
                        DWORD nb = remote_load_library(process, inject_path);
                        fprintf(stderr, "eject: injected %s at 0x%08lx\n", inject_path,
                                (unsigned long)nb);
                    }
                    CloseHandle(th);
                }
            }

            /* Fallback (and the only path when drain.dll is unavailable):
               loop here, much faster than a fresh eject.exe per shot: the
               game (or Steam's overlay) LoadLibrarys dinput8.dll by name
               again while it runs, replenishing the reference this drops
               - hundreds of one-shot ejects (2026-12-13) never unloaded
               it, but decrements arriving faster than reloads reach zero.
               Recheck the module list and stop the moment it is gone. */
            while (!gone && tries < 20000) {
                HANDLE thread = CreateRemoteThread(process, NULL, 0, free_library, bases[i], 0, NULL);
                DWORD code = 0;
                if (!thread) {
                    fprintf(stderr, "CreateRemoteThread failed: %lu\n", (unsigned long)GetLastError());
                    break;
                }
                WaitForSingleObject(thread, 15000);
                GetExitCodeThread(thread, &code);
                CloseHandle(thread);
                freed = code != 0;
                tries++;
                if (!freed) break;
                if (tries % 100 == 0 && !module_still_loaded(pid, bases[i], names[i])) {
                    gone = 1;
                    break;
                }
            }
            if (!gone && freed) gone = !module_still_loaded(pid, bases[i], names[i]);
            if (gone && inject_path && !drained) {
                DWORD nb = remote_load_library(process, inject_path);
                fprintf(stderr, "eject: injected %s at 0x%08lx\n", inject_path, (unsigned long)nb);
            }
            if (!inject_path && hidden_done) MoveFileA(hidden, paths[i]);
            printf("%s %s in pid %lu (drain=%d, %d FreeLibrary calls)\n", names[i],
                   gone ? "unloaded" : "NOT unloaded", (unsigned long)pid, drained, tries);
            ok += gone;
        }

        /* Unload the drainer itself (only once its thread has finished:
           freeing it under a running DrainThread would crash it). */
        if (drain_rbase && drain_done) {
            HANDLE th = CreateRemoteThread(process, NULL, 0, free_library,
                                           (LPVOID)(DWORD_PTR)drain_rbase, 0, NULL);
            if (th) {
                WaitForSingleObject(th, 15000);
                CloseHandle(th);
            }
        }
        if (drain_local) FreeLibrary(drain_local);
        CloseHandle(process);
        return ok ? 0 : 1;
    }
}
