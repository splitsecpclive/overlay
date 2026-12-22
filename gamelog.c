/* The game's own log. The retail build still passes its messages to a print
   function whose body is a lone ret (0x7D8120 in the Steam build, with int3
   padding behind it). With game_log=1 in overlay.ini that ret becomes a jump
   here, and each message goes to game.log beside the game: the only place the
   game says why it left a lobby or gave up on a race. */
#include "overlay_internal.h"

#define LOG_STUB ((BYTE *)0x007D8120)
#define RECENT 64       /* a message among the last this many is not repeated */
#define MAX_LINES 50000 /* then stop: some callers are in every frame */

static CRITICAL_SECTION g_lock;
static FILE *g_file;
static DWORD g_recent[RECENT];
static int g_next, g_lines, g_tried, g_on;
static BYTE g_saved[5];

/* The arguments are whatever the caller pushed for a printf; a call whose
   format and arguments do not match must not take the game down. */
static int format(char *out, size_t size, const char *fmt, va_list args) {
    int ok = 0;
    __try {
        _vsnprintf(out, size - 1, fmt, args);
        out[size - 1] = 0;
        ok = 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        ok = 0;
    }
    return ok;
}

/* The game logs tens of thousands of lines while loading; only formats about
   the network and the lobby are worth formatting at all. */
static int wanted(const char *fmt) {
    static const char *const words[] = {"ATV", "Net", "NET", "obby", "eer", "slot", "Slot", "RS :", "eady",
                                        "tart", "layer", "igrat", "imed out", "eturn", "Host_", "tation"};
    int yes = 0;
    __try {
        for (int i = 0; i < (int)(sizeof words / sizeof *words) && !yes; i++)
            yes = strstr(fmt, words[i]) != NULL;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        yes = 0;
    }
    return yes;
}

static void __cdecl record(const char *const *frame) {
    const char *fmt = frame[0];
    char text[512];
    if (!fmt || !wanted(fmt)) return;
    DWORD error = GetLastError();
    if (!format(text, sizeof text, fmt, (va_list)(frame + 1))) {
        _snprintf(text, sizeof text - 1, "(unreadable arguments) %.400s", fmt);
        text[sizeof text - 1] = 0;
    }
    size_t n = strlen(text);
    while (n && (text[n - 1] == '\n' || text[n - 1] == '\r')) text[--n] = 0;
    if (!n) {
        SetLastError(error);
        return;
    }
    DWORD hash = 2166136261u;
    for (size_t i = 0; i < n; i++) hash = (hash ^ (BYTE)text[i]) * 16777619u;

    EnterCriticalSection(&g_lock);
    int seen = 0;
    for (int i = 0; i < RECENT; i++)
        if (g_recent[i] == hash) seen = 1;
    if (!seen && g_file && g_lines < MAX_LINES) {
        SYSTEMTIME t;
        GetLocalTime(&t);
        g_recent[g_next] = hash;
        g_next = (g_next + 1) % RECENT;
        g_lines++;
        fprintf(g_file, "%02u:%02u:%02u.%03u %s\n", t.wHour, t.wMinute, t.wSecond, t.wMilliseconds, text);
        fflush(g_file);
    }
    LeaveCriticalSection(&g_lock);
    SetLastError(error);
}

/* In place of the ret: every register and flag stays as the caller had it,
   the floating-point ones too (formatting a float would change them). */
static __declspec(naked) void thunk(void) {
    __asm {
        pushfd
        pushad
        mov ebp, esp
        sub esp, 528
        and esp, -16
        fxsave [esp]
        cld
        lea eax, [ebp + 40] ; past the flags, registers and return address
        push eax
        call record
        add esp, 4
        fxrstor [esp]
        mov esp, ebp
        popad
        popfd
        ret
    }
}

static int write_stub(const BYTE *bytes) {
    DWORD old;
    if (!VirtualProtect(LOG_STUB, 5, PAGE_EXECUTE_READWRITE, &old)) return 0;
    memcpy(LOG_STUB, bytes, 5);
    VirtualProtect(LOG_STUB, 5, old, &old);
    FlushInstructionCache(GetCurrentProcess(), LOG_STUB, 5);
    return 1;
}

void maybe_hook_gamelog(void) {
    static const BYTE stub[5] = {0xC3, 0xCC, 0xCC, 0xCC, 0xCC};
    char path[MAX_PATH];
    if (g_tried) return;
    g_tried = 1;
    snprintf(path, sizeof path, "%s\\overlay.ini", g_dir);
    if (!GetPrivateProfileIntA("overlay", "game_log", 0, path)) return;
    if (IsBadReadPtr(LOG_STUB, 5) || memcmp(LOG_STUB, stub, 5)) {
        say("game log: the print stub is not where expected, not hooked");
        return;
    }
    snprintf(path, sizeof path, "%s\\game.log", g_dir);
    g_file = fopen(path, "w");
    if (!g_file) return;
    InitializeCriticalSection(&g_lock);
    BYTE jump[5] = {0xE9};
    *(LONG *)(jump + 1) = (LONG)((BYTE *)thunk - (LOG_STUB + 5));
    memcpy(g_saved, stub, 5);
    g_on = write_stub(jump);
    say(g_on ? "game log: writing game.log" : "game log: could not hook");
}

/* The lock and file stay: a call may still be inside. */
void gamelog_unhook(void) {
    if (g_on && write_stub(g_saved)) g_on = 0;
}
