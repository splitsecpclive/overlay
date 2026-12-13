/*
 * drain.dll: helper for eject.exe.
 *
 * eject.exe loads this into the target process and starts DrainThread
 * on a remote thread with the module to unload as the argument. The
 * thread calls FreeLibrary on it in a tight in-process loop until the
 * module is actually gone (GetModuleHandleEx stops resolving it).
 *
 * The installed release dinput8.dll is LoadLibrary'd by name again
 * and again by something in the game process (the Steam overlay /
 * the game's input code), so eject.exe's one-remote-thread-per-call
 * loop never reached refcount zero in 20,000 tries: reloads outran
 * thread creation. This loop decrements at in-process speed and
 * wins in the gap between reloads. The proxy never frees the system
 * dinput8.dll it loaded, so the game's input device (an object in
 * the system DLL) survives the proxy unloading.
 */
#include <windows.h>

__declspec(dllexport) DWORD WINAPI DrainThread(HMODULE target) {
    /* Bounded so a target that keeps being reloaded at the same base
       leaves this thread finished rather than hammering forever.
       Return codes (eject.exe prints the thread exit code):
       0x8Y00ITR-shaped diagnostics - high byte 0x81 = iteration cap,
       0x82 = FreeLibrary failed, 0x83 = presence check failed on the
       first pass; low bits are the iteration count. Plain 0 = the
       module stopped resolving (the success path). */
    for (int i = 0; i < 50000000; i++) {
        HMODULE h = NULL;
        if (!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                (LPCSTR)target, &h) ||
            h != target)
            return i ? 0 : 0x83000000u;
        if (!FreeLibrary(target)) return 0x82000000u | (DWORD)i;
    }
    return 0x81000000u;
}

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID reserved) {
    (void)reserved;
    if (reason == DLL_PROCESS_ATTACH) DisableThreadLibraryCalls(instance);
    return TRUE;
}
