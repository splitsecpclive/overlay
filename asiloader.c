/*
 * asi-loader-dinput8.dll: a minimal ASI loader for local development.
 *
 * Named dinput8.dll next to SplitSecond.exe, it forwards DirectInput
 * calls via proxy.c (linked in, exports from dinput8.def) and, on a
 * thread spawned from DllMain, LoadLibrarys one *.asi from the exe's
 * directory (the dev name first, then the release name, then any
 * other .asi) - the same job Ultimate ASI Loader does, but with
 * plain LoadLibrary and no loader tricks: that loader's dinput8
 * crashes this SecuROM-protected exe deterministically (fault in
 * the game's own code), while a plain proxy in its place boots
 * fine. Loading two overlay copies in one launch is not allowed:
 * the second forces a takeover unload during boot, which crashes.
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
    static const char *const pref[] = {"splitsecpclive-overlay-dev.asi",
                                       "splitsecpclive-overlay.asi"};
    char dir[MAX_PATH];
    char path[MAX_PATH];
    int i;
    (void)unused;
    if (!GetModuleFileNameA(NULL, dir, sizeof dir)) return 0; /* the exe */
    {
        char *slash = strrchr(dir, '\\');
        if (slash) *slash = 0;
    }
    /* Exactly one overlay per launch: a second copy loaded here
       forces a takeover unload during boot, which crashes. */
    for (i = 0; i < 2; i++) {
        _snprintf(path, sizeof path, "%s\\%s", dir, pref[i]);
        if (GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES && LoadLibraryA(path)) return 0;
    }
    {
        char pat[MAX_PATH];
        WIN32_FIND_DATAA fd;
        HANDLE h;
        _snprintf(pat, sizeof pat, "%s\\*.asi", dir);
        h = FindFirstFileA(pat, &fd);
        if (h == INVALID_HANDLE_VALUE) return 0;
        do {
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
            _snprintf(path, sizeof path, "%s\\%s", dir, fd.cFileName);
            if (LoadLibraryA(path)) break;
        } while (FindNextFileA(h, &fd));
        FindClose(h);
    }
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
