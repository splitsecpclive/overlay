/* Extracted from overlay.c; see overlay_internal.h for the parts
   shared with the rest of the overlay. */
#include "overlay_internal.h"

/* ---- dinput8.dll proxy --------------------------------------------------

   Named dinput8.dll next to SplitSecond.exe, this DLL is what the game
   loads for DirectInput; dinput8.def exports these, and each passes the call
   on to the system's dinput8.dll (System32, or SysWOW64 for this 32-bit
   game: GetSystemDirectory gives the right one). Loaded on the first call,
   never from DllMain. */

static HMODULE g_dinput8;

static FARPROC real_dinput8(const char *name) {
    if (!g_dinput8) {
        char path[MAX_PATH];
        UINT n = GetSystemDirectoryA(path, MAX_PATH);
        if (!n || n + 13 > MAX_PATH) return NULL;
        strcat(path, "\\dinput8.dll");
        HMODULE m = LoadLibraryA(path);
        if (!m) {
            say("could not load %s: DirectInput will fail", path);
            return NULL;
        }
        g_dinput8 = m;
    }
    return GetProcAddress(g_dinput8, name);
}

HRESULT WINAPI proxy_DirectInput8Create(HINSTANCE instance, DWORD version, REFIID riid, LPVOID *out,
                                        LPUNKNOWN outer) {
    typedef HRESULT(WINAPI * Fn)(HINSTANCE, DWORD, REFIID, LPVOID *, LPUNKNOWN);
    Fn fn = (Fn)real_dinput8("DirectInput8Create");
    return fn ? fn(instance, version, riid, out, outer) : E_FAIL;
}

HRESULT WINAPI proxy_DllCanUnloadNow(void) {
    typedef HRESULT(WINAPI * Fn)(void);
    Fn fn = (Fn)real_dinput8("DllCanUnloadNow");
    return fn ? fn() : S_FALSE;
}

HRESULT WINAPI proxy_DllGetClassObject(REFCLSID clsid, REFIID riid, LPVOID *out) {
    typedef HRESULT(WINAPI * Fn)(REFCLSID, REFIID, LPVOID *);
    Fn fn = (Fn)real_dinput8("DllGetClassObject");
    return fn ? fn(clsid, riid, out) : E_FAIL;
}

HRESULT WINAPI proxy_DllRegisterServer(void) {
    typedef HRESULT(WINAPI * Fn)(void);
    Fn fn = (Fn)real_dinput8("DllRegisterServer");
    return fn ? fn() : E_FAIL;
}

HRESULT WINAPI proxy_DllUnregisterServer(void) {
    typedef HRESULT(WINAPI * Fn)(void);
    Fn fn = (Fn)real_dinput8("DllUnregisterServer");
    return fn ? fn() : E_FAIL;
}

