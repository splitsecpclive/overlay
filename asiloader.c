/*
 * asi-loader-dinput8.dll: a minimal ASI loader for local development.
 *
 * Named dinput8.dll next to SplitSecond.exe, it forwards DirectInput
 * calls via proxy.c (linked in, exports from dinput8.def) and, on a
 * thread spawned from DllMain, LoadLibrarys every *.asi in the exe's
 * directory - the same job Ultimate ASI Loader does, but with plain
 * LoadLibrary and no loader tricks: that loader's dinput8 crashes
 * this SecuROM-protected exe deterministically (fault in the game's
 * own code), while a plain proxy in its place boots fine.
 *
 * The point locally: the overlay then lives in the .asi, whose
 * loader refcount is 1 and which nothing reloads by name, so
 * eject.exe can unload it live (releasing the release mutex) and a
 * dev injection can take over without restarting the game. With a
 * dev build in the .asi, later dev injections take over directly
 * via the dev stop event, no eject needed.
 */
#include <windows.h>
#include <stdio.h>
#include <string.h>

/* proxy.c reports a failed system-DirectInput load through say();
   the loader has no log of its own. */
void say(const char *fmt, ...) {
    (void)fmt;
}

static DWORD WINAPI load_asis(LPVOID unused) {
    char dir[MAX_PATH];
    char pat[MAX_PATH];
    WIN32_FIND_DATAA fd;
    HANDLE h;
    (void)unused;
    if (!GetModuleFileNameA(NULL, dir, sizeof dir)) return 0; /* the exe */
    {
        char *slash = strrchr(dir, '\\');
        if (slash) *slash = 0;
    }
    _snprintf(pat, sizeof pat, "%s\\*.asi", dir);
    h = FindFirstFileA(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) return 0;
    do {
        char path[MAX_PATH];
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        _snprintf(path, sizeof path, "%s\\%s", dir, fd.cFileName);
        LoadLibraryA(path);
    } while (FindNextFileA(h, &fd));
    FindClose(h);
    return 0;
}

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID reserved) {
    (void)reserved;
    if (reason == DLL_PROCESS_ATTACH) {
        HANDLE th;
        DisableThreadLibraryCalls(instance);
        th = CreateThread(NULL, 0, load_asis, NULL, 0, NULL);
        if (th) CloseHandle(th);
    }
    return TRUE;
}
