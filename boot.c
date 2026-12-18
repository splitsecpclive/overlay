/* Extracted from overlay.c; see overlay_internal.h for the parts
   shared with the rest of the overlay. */
#include "overlay_internal.h"

/* ---- Boot intro skip and straight to the main menu -----------------------
   Adapted from Back on Air (https://github.com/xenophobentx/back-on-air),
   src/intro.cpp and src/boot.cpp, Copyright (c) 2026 xenophobentx, MIT
   licence (see NOTICE in this repository). The boot movies (cIntroState)
   are skippable by a pad button press along the game's own path, and the
   title screen's Press Start overlay (layer 8) is passed the same way the
   game passes it on a Start press. Where Back on Air taps A through its
   virtual-pad layer, this overlay synthesizes pad 0 state (and
   capabilities) in an XInputGetState/XInputGetCapabilities IAT hook while
   the boot runs, and passes the title screen by wrapping its update
   vtable slot. The XInput taps alone did not skip the movies here (the
   117.5 s playlist played in full), so the intro watch also taps Enter
   through the system input in the same windows - masked out of the
   own-input watch below - and runs to 150 s. Nothing in the game is
   written beyond that one slot (only while it still holds the known
   original). The taps stop at the intro's end byte, at the player's
   first own input, at the main menu, or at a timeout, so they can never
   reach a race.
   Settings in overlay.ini: skip_intro (default 1) and boot_to_menu
   (default: skip_intro). Environment SS_SKIP_INTRO / SS_BOOT_TO_MENU
   override, as in Back on Air. */
#define BOOT_INTRO_DONE 0x00D660C4u
#define BOOT_INTRO_STATE 0x00D6606Cu
#define BOOT_SCREEN_MGR 0x00D64E04u
#define BOOT_LAYER_STACK 0x00D64E0Cu
#define BOOT_POPUPS 0x00D64E10u
#define BOOT_TITLE_VT 0x00BAA2FCu
#define BOOT_TITLE_SLOT15 (BOOT_TITLE_VT + 15 * 4)
#define BOOT_TITLE_UPDATE_ORIG 0x0044DDA0u
#define BOOT_TITLE_SLOT0 0x0044DAF0u
#define BOOT_TITLE_SLOT1 0x00457400u
#define BOOT_LAYER_PUSH 0x00425F30u
#define BOOT_TITLE_START 0x0044DBC0u

typedef struct BootPad {
    WORD wButtons;
    BYTE bLeftTrigger, bRightTrigger;
    SHORT sThumbLX, sThumbLY, sThumbRX, sThumbRY;
} BootPad;
typedef struct BootXInputState {
    DWORD packet;
    BootPad pad;
} BootXInputState;
typedef struct BootCaps {
    BYTE type, subtype;
    WORD flags;
    BootPad pad;
    WORD vibration_left, vibration_right;
} BootCaps;
typedef DWORD(WINAPI *XInputGetStateFn)(DWORD, BootXInputState *);
typedef DWORD(WINAPI *XInputGetCapsFn)(DWORD, DWORD, BootCaps *);

static XInputGetStateFn g_xinput_get_state_orig;
static XInputGetCapsFn g_xinput_get_caps_orig;
static volatile LONG g_boot_user;
static volatile LONG g_intro_active;
static volatile LONG g_boot_menu_active;
static volatile LONG g_boot_threads; /* boot watch threads still running */
static volatile LONG g_title_done;
static DWORD g_boot_t0;
static DWORD g_title_seen;
static DWORD g_synth_packet;
/* The boot playlist measured 117.5 s on the Steam build (2026-12-13), not
   the "well under a minute" Back on Air assumes with its virtual pad: the
   XInput taps below apparently never reach the movie skip (the movies ran
   their full length in both sessions logged), so the intro watch also taps
   Enter through the system input - the path the login paste uses, which
   the game demonstrably reads - in the same tap windows, and the timeout
   covers the whole playlist. The counters are logged when the taps stop:
   zero polls means the game never asks XInput during boot at all. */
#define BOOT_INTRO_TIMEOUT_MS 150000
static volatile LONG g_xinput_calls, g_xinput_taps;
static volatile DWORD g_boot_synth_until; /* tick until which Enter edges are ours */

static int boot_ini_bool(const char *name, int dflt) {
    char path[MAX_PATH], value[32];
    snprintf(path, sizeof path, "%s\\overlay.ini", g_dir);
    if (!GetPrivateProfileStringA("overlay", name, "", value, sizeof value, path) || !value[0])
        return dflt;
    return _stricmp(value, "0") && _stricmp(value, "false") && _stricmp(value, "no") &&
           _stricmp(value, "off");
}

static void boot_user_input(void) {
    if (g_intro_active || g_boot_menu_active)
        say("[boot] the player pressed a button; the taps stop");
    InterlockedExchange(&g_boot_user, 1);
}

static int boot_tap_now(void) {
    DWORD t;
    if (!g_intro_active || g_boot_user) return 0;
    t = GetTickCount() - g_boot_t0;
    if (t >= BOOT_INTRO_TIMEOUT_MS || t < 3000) return 0; /* 120 ms pressed, 360 ms released */
    return (t / 120) % 4 == 0;
}

static void boot_send_enter(int down) {
    INPUT in;
    memset(&in, 0, sizeof in);
    in.type = INPUT_KEYBOARD;
    in.ki.wVk = VK_RETURN;
    in.ki.dwFlags = down ? 0 : KEYEVENTF_KEYUP;
    SendInput(1, &in, sizeof in);
    /* Our own tap must not read back as the player's press (boot_new_key
       watches for exactly this edge): mask Enter edges for a little
       either side of the burst. */
    g_boot_synth_until = GetTickCount() + (down ? 400 : 200);
}

static DWORD WINAPI hook_xinput_get_state(DWORD index, BootXInputState *state) {
    DWORD r = g_xinput_get_state_orig ? g_xinput_get_state_orig(index, state)
                                      : ERROR_DEVICE_NOT_CONNECTED;
    InterlockedIncrement(&g_xinput_calls);
    if (r == ERROR_SUCCESS && state && state->pad.wButtons) boot_user_input();
    if (index == 0 && g_intro_active && state) {
        /* Present pad 0 for the whole intro (as Back on Air's virtual pad
           does), tapping A in windows; only presenting it while tapping
           reads as a pad reconnecting four times a second. */
        if (r == ERROR_SUCCESS) {
            if (boot_tap_now()) {
                state->pad.wButtons |= 0x1000; /* A */
                InterlockedIncrement(&g_xinput_taps);
            }
        } else {
            memset(state, 0, sizeof *state);
            state->pad.wButtons = boot_tap_now() ? 0x1000 : 0;
            if (state->pad.wButtons) InterlockedIncrement(&g_xinput_taps);
            state->packet = ++g_synth_packet;
            r = ERROR_SUCCESS;
        }
    }
    return r;
}

static DWORD WINAPI hook_xinput_get_caps(DWORD index, DWORD flags, BootCaps *caps) {
    DWORD r = g_xinput_get_caps_orig ? g_xinput_get_caps_orig(index, flags, caps)
                                     : ERROR_DEVICE_NOT_CONNECTED;
    (void)flags;
    if (index == 0 && r != ERROR_SUCCESS && g_intro_active && caps) {
        memset(caps, 0, sizeof *caps);
        caps->type = 1;    /* gamepad */
        caps->subtype = 1; /* standard */
        caps->pad.wButtons = 0xFFFF;
        caps->pad.bLeftTrigger = 0xFF;
        caps->pad.bRightTrigger = 0xFF;
        r = ERROR_SUCCESS;
    }
    return r;
}

static DWORD WINAPI boot_intro_watch(LPVOID unused) {
    int sent_down = 0;
    (void)unused;
    while (GetTickCount() - g_boot_t0 < BOOT_INTRO_TIMEOUT_MS) {
        BYTE done = 0;
        int tap;
        if (g_boot_user) {
            g_intro_active = 0;
            say("[boot] intro: the player's input stops the taps after %.1f s "
                "(XInputGetState polled %ld times, A presented %ld)",
                (GetTickCount() - g_boot_t0) / 1000.0, (long)g_xinput_calls,
                (long)g_xinput_taps);
            InterlockedDecrement(&g_boot_threads);
            return 0;
        }
        if (peek(BOOT_INTRO_DONE, &done, 1) && done) {
            g_intro_active = 0;
            say("[boot] intro: the boot movies are over after %.1f s; the taps stop "
                "(XInputGetState polled %ld times, A presented %ld)",
                (GetTickCount() - g_boot_t0) / 1000.0, (long)g_xinput_calls,
                (long)g_xinput_taps);
            InterlockedDecrement(&g_boot_threads);
            return 0;
        }
        tap = boot_tap_now();
        if (tap && !sent_down) {
            /* SendInput goes to the foreground window: never tap Enter
               into another app while the game is in the background. */
            if (game_has_focus()) {
                boot_send_enter(1);
                sent_down = 1;
            }
        } else if (!tap && sent_down) {
            boot_send_enter(0);
            sent_down = 0;
        }
        Sleep(20);
    }
    if (sent_down) boot_send_enter(0);
    g_intro_active = 0;
    say("[boot] intro: the intro end was not seen within %d s; the taps stop "
        "(XInputGetState polled %ld times, A presented %ld)",
        BOOT_INTRO_TIMEOUT_MS / 1000, (long)g_xinput_calls, (long)g_xinput_taps);
    InterlockedDecrement(&g_boot_threads);
    return 0;
}

/* The title update is thiscall (ECX = the screen, dt on the stack); for
   (ptr, float) __fastcall puts the same things in the same places. The
   layer push (ret 0x10) and title start (ret 4) are true thiscall, called
   through the naked thunks below (MSVC's C mode has no __thiscall). */
typedef void (__fastcall *TitleUpdateFn)(void *self, float dt);

#pragma warning(push)
#pragma warning(disable : 4100) /* the thunks below read their arguments in asm */
__declspec(naked) static void boot_layer_push_fn(void *stack, int pop, int id, int z1, int z2) {
    __asm {
        mov ecx, [esp + 4]
        push dword ptr [esp + 20]
        push dword ptr [esp + 20]
        push dword ptr [esp + 20]
        push dword ptr [esp + 20]
        mov eax, BOOT_LAYER_PUSH
        call eax
        ret
    }
}

__declspec(naked) static void boot_title_start_fn(void *title, int pad) {
    __asm {
        mov ecx, [esp + 4]
        push dword ptr [esp + 8]
        mov eax, BOOT_TITLE_START
        call eax
        ret
    }
}
#pragma warning(pop)

struct BootFe {
    int screen, screen_state, layer, save_state, popup, intro_step;
};

static struct BootFe boot_read_fe(void) {
    struct BootFe f;
    DWORD sm, ls, pm, n, ids, tab, scr, top, obj;
    memset(&f, 0xff, sizeof f);
    f.screen = f.screen_state = f.layer = f.save_state = f.popup = f.intro_step = -1;
    f.intro_step = (int)word(BOOT_INTRO_STATE + 0x14);
    sm = word(BOOT_SCREEN_MGR);
    if (sm && peek(sm + 0x24, &n, 4)) {
        ids = word(sm + 0x28);
        if (n > 0 && n < 64 && peek(ids + 4 * (n - 1), &n, 4))
            f.screen = (int)word(ids + 4 * (n - 1));
        tab = word(sm + 4);
        if (f.screen >= 0 && f.screen < 0x80 && tab) {
            scr = word(tab + f.screen * 0x98 + 0x94);
            if (scr) f.screen_state = (int)word(scr + 0x90);
        }
    }
    ls = word(BOOT_LAYER_STACK);
    if (ls && peek(ls + 0x54, &top, 4)) {
        if ((int)top >= 0 && top < 64) {
            obj = word(ls + 0xC + 4 * top);
            if (obj) {
                f.layer = (int)word(obj + 4);
                if (f.layer == 0x18) f.save_state = (int)word(obj + 0x74);
            }
        }
    }
    pm = word(BOOT_POPUPS);
    if (pm) f.popup = (int)word(pm + 0x4C);
    return f;
}

static void __fastcall hook_title_update(void *self, float dt) {
    DWORD ls, top, obj, now;
    ((TitleUpdateFn)(UINT_PTR)BOOT_TITLE_UPDATE_ORIG)(self, dt);
    if (!g_boot_menu_active || g_boot_user || g_title_done || !self) return;
    if (word((DWORD)(UINT_PTR)self + 0x90) != 2) return; /* not shown yet */
    ls = word(BOOT_LAYER_STACK);
    if (!ls || !peek(ls + 0x54, &top, 4) || (int)top < 0 || top >= 64) return;
    obj = word(ls + 0xC + 4 * top);
    if (!obj || (int)word(obj + 4) != 8) { /* layer 8: Press Start */
        g_title_seen = 0;
        return;
    }
    now = GetTickCount();
    if (!g_title_seen) {
        g_title_seen = now ? now : 1;
        say("[boot] title screen: Press Start is up after %.1f s",
            (now - g_boot_t0) / 1000.0);
        return;
    }
    if (now - g_title_seen < 400) return; /* its slide-in */
    InterlockedExchange(&g_title_done, 1);
    say("[boot] title screen: Press Start passed for pad 0 after %.1f s",
        (now - g_boot_t0) / 1000.0);
    boot_layer_push_fn((void *)(UINT_PTR)ls, 1, 8, 0, 0);
    boot_title_start_fn(self, 0);
}

static int boot_write_word(DWORD address, DWORD value) {
    DWORD old, back;
    if (!VirtualProtect((void *)(UINT_PTR)address, 4, PAGE_READWRITE, &old)) return 0;
    *(DWORD *)(UINT_PTR)address = value;
    VirtualProtect((void *)(UINT_PTR)address, 4, old, &back);
    return 1;
}

static int g_boot_title_hooked; /* title vtable slot 15 holds hook_title_update */

static int boot_hook_title(void) {
    int i;
    for (i = 0; i < 400; ++i) {
        DWORD probe = 0;
        if (peek(BOOT_TITLE_VT, &probe, 0x40) && word(BOOT_TITLE_VT) == BOOT_TITLE_SLOT0 &&
            word(BOOT_TITLE_VT + 4) == BOOT_TITLE_SLOT1) {
            DWORD cur = word(BOOT_TITLE_SLOT15);
            if (cur != BOOT_TITLE_UPDATE_ORIG) {
                say("[boot] the title screen's slot 15 holds %08lx, not the known build's; "
                    "boot_to_menu off",
                    (unsigned long)cur);
                return 0;
            }
            if (!boot_write_word(BOOT_TITLE_SLOT15, (DWORD)(UINT_PTR)hook_title_update)) {
                say("[boot] cannot write the title screen's vtable (error %lu); boot_to_menu off",
                    GetLastError());
                return 0;
            }
            g_boot_title_hooked = 1;
            return 1;
        }
        Sleep(50);
    }
    say("[boot] the title screen's vtable never looked like the known build's; boot_to_menu off");
    return 0;
}

static int boot_new_key(BYTE prev[256]) {
    DWORD pid = 0;
    int hit = 0, vk;
    if (GetForegroundWindow()) GetWindowThreadProcessId(GetForegroundWindow(), &pid);
    for (vk = 8; vk < 0xFF; ++vk) {
        int down = (GetAsyncKeyState(vk) & 0x8000) != 0;
        int ours = vk == VK_RETURN && (LONG)(GetTickCount() - g_boot_synth_until) < 0;
        if (down && !prev[vk] && pid == GetCurrentProcessId() && !ours) hit = 1;
        prev[vk] = (BYTE)down;
    }
    return hit;
}

static DWORD WINAPI boot_menu_watch(LPVOID unused) {
    BYTE keys[256] = {0};
    struct BootFe last;
    int intro_logged = 0, key_logged = 0;
    (void)unused;
    if (!boot_hook_title()) {
        g_boot_menu_active = 0;
        InterlockedDecrement(&g_boot_threads);
        return 0;
    }
    say("[boot] boot_to_menu on: the title screen's Press Start is passed for pad 0");
    boot_new_key(keys); /* what is already held does not count */
    memset(&last, 0xFF, sizeof last);
    while (g_boot_menu_active) {
        BYTE done = 0;
        struct BootFe f;
        if (g_boot_user) {
            say("[boot] the player pressed a button after %.1f s; boot_to_menu hands off",
                (GetTickCount() - g_boot_t0) / 1000.0);
            g_boot_menu_active = 0;
            break;
        }
        if (boot_new_key(keys)) {
            /* A press while the boot movies still run cannot skip them
               (that is why boot_to_menu is armed), and handing off then
               leaves the title screen waiting forever - the failure seen
               2026-12-13. Only a press once the play list is over counts
               as the player taking over. */
            if (!intro_logged) {
                if (!key_logged) {
                    key_logged = 1;
                    say("[boot] a key was pressed during the boot movies; "
                        "boot_to_menu stays armed");
                }
            } else {
                boot_user_input();
                g_boot_menu_active = 0;
                break;
            }
        }
        if (GetTickCount() - g_boot_t0 > 180000) {
            say("[boot] the main menu was not seen within 180 s; boot_to_menu hands off");
            g_boot_menu_active = 0;
            break;
        }
        if (!intro_logged && peek(BOOT_INTRO_DONE, &done, 1) && done) {
            intro_logged = 1;
            say("[boot] the boot play list is over after %.1f s",
                (GetTickCount() - g_boot_t0) / 1000.0);
        }
        f = boot_read_fe();
        if (memcmp(&f, &last, sizeof f)) {
            say("[boot] %.2f s: screen %d (state %d), top layer %d, save step %d, popup %d, "
                "intro step %d",
                (GetTickCount() - g_boot_t0) / 1000.0, f.screen, f.screen_state, f.layer,
                f.save_state, f.popup, f.intro_step);
            last = f;
        }
        if (f.screen == 9 && f.screen_state == 2 && f.layer != 0x18) {
            say("[boot] main menu reached after %.1f s with no button pressed",
                (GetTickCount() - g_boot_t0) / 1000.0);
            focus_game_window("main menu"); /* unfocused, Windows keeps the loading cursor up */
            g_boot_menu_active = 0;
            break;
        }
        if (f.layer == 0x25) { /* profile creation: a name to type */
            say("[boot] no profile yet (profile creation: a name to type); boot_to_menu hands off");
            g_boot_menu_active = 0;
            break;
        }
        Sleep(30);
    }
    InterlockedDecrement(&g_boot_threads);
    return 0;
}

static int g_xinput_hook_tried;
static int g_boot_started;

/* The boot bypass belongs to the copy that loads while the game boots.
   A dev copy injected over a running game must not start it again: at
   the main menu the title screen's Press Start pass calls its start
   function on a screen the game has already left, and the game crashes
   in a string assign (game RVA 0x12F6B2, a write through a null
   `this`). The named marker survives this copy and the next one. */
static HANDLE g_boot_once;
static int boot_done_in_process(void) {
    char name[64];
    FILETIME created, exited, kernel_time, user_time, now;
    ULONGLONG age_ms = 0;
    _snprintf(name, sizeof name, "Local\\splitsecpclive-boot-%lu", GetCurrentProcessId());
    g_boot_once = CreateMutexA(NULL, FALSE, name);
    if (g_boot_once && GetLastError() == ERROR_ALREADY_EXISTS) {
        say("[boot] a copy already ran the boot bypass in this process; not arming it again");
        return 1;
    }
    if (GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel_time, &user_time)) {
        GetSystemTimeAsFileTime(&now);
        age_ms = ((((ULONGLONG)now.dwHighDateTime << 32) | now.dwLowDateTime) -
                  (((ULONGLONG)created.dwHighDateTime << 32) | created.dwLowDateTime)) /
                 10000;
        if (age_ms > 60000) {
            say("[boot] the game has run %.0f s already; the boot bypass stays off",
                age_ms / 1000.0);
            return 1;
        }
    }
    return 0;
}

/* Every export-table and IAT entry patched below is recorded here so
   boot_unhook_xinput can restore it: a taken-over or ejected copy
   must not leave the XInput modules (or the exe's IAT) pointing into
   unloaded code - the game's next pad poll would jump there. */
static struct {
    DWORD *eat;
    DWORD orig_rva;
} g_boot_eat[6];
static int g_boot_eat_n;
static struct {
    UINT_PTR *slot;
    UINT_PTR orig;
} g_boot_iat[8];
static int g_boot_iat_n;

/* Patch the XInput module's own export table too: a game that resolves
   XInputGetState itself (by ordinal import or GetProcAddress into a
   variable) then still lands on the hook. The IAT patch in
   maybe_hook_xinput covers ordinary imports; this covers the rest.
   Export entries hold RVAs; a forwarder's entry points at a string
   inside the export directory and is left alone. */
static void boot_patch_exports(HMODULE mod, const char *name) {
    IMAGE_DOS_HEADER *dos = (IMAGE_DOS_HEADER *)mod;
    IMAGE_NT_HEADERS *nt;
    IMAGE_EXPORT_DIRECTORY *exp;
    DWORD *eat, *names;
    WORD *ords;
    DWORD i;
    if (!mod || dos->e_magic != IMAGE_DOS_SIGNATURE) return;
    nt = (IMAGE_NT_HEADERS *)((BYTE *)mod + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return;
    exp = (IMAGE_EXPORT_DIRECTORY *)((BYTE *)mod +
        nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT].VirtualAddress);
    if (!exp->AddressOfFunctions || !exp->AddressOfNames) return;
    eat = (DWORD *)((BYTE *)mod + exp->AddressOfFunctions);
    names = (DWORD *)((BYTE *)mod + exp->AddressOfNames);
    ords = (WORD *)((BYTE *)mod + exp->AddressOfNameOrdinals);
    for (i = 0; i < exp->NumberOfNames; i++) {
        const char *entry = (const char *)mod + names[i];
        UINT_PTR hook;
        DWORD old, rva;
        if (strcmp(entry, "XInputGetState") == 0)
            hook = (UINT_PTR)hook_xinput_get_state;
        else if (strcmp(entry, "XInputGetCapabilities") == 0)
            hook = (UINT_PTR)hook_xinput_get_caps;
        else
            continue;
        rva = eat[ords[i]];
        if (rva >= nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT].VirtualAddress &&
            rva < nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT].VirtualAddress +
                      nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT].Size) {
            say("[boot] %s in %s is a forwarder; export patch skipped", entry, name);
            continue;
        }
        if ((UINT_PTR)mod + rva == hook) continue;
        if (!VirtualProtect(&eat[ords[i]], sizeof(DWORD), PAGE_READWRITE, &old)) {
            say("[boot] %s export table not writable", entry);
            continue;
        }
        if (g_boot_eat_n < 6) {
            g_boot_eat[g_boot_eat_n].eat = &eat[ords[i]];
            g_boot_eat[g_boot_eat_n].orig_rva = rva;
            g_boot_eat_n++;
        }
        eat[ords[i]] = (DWORD)(hook - (UINT_PTR)mod);
        VirtualProtect(&eat[ords[i]], sizeof(DWORD), old, &old);
        say("[boot] %s export in %s patched", entry, name);
    }
}

void maybe_hook_xinput(void) {
    static const char *names[] = {"xinput1_3.dll", "xinput1_4.dll", "xinput9_1_0.dll"};
    HMODULE base, mods[3];
    IMAGE_DOS_HEADER *dos;
    IMAGE_NT_HEADERS *nt;
    IMAGE_IMPORT_DESCRIPTOR *desc;
    int i;
    for (i = 0; i < 3; i++) mods[i] = GetModuleHandleA(names[i]);
    if (!mods[0] && !mods[1] && !mods[2]) {
        if (++g_xinput_hook_tried < 600) return; /* the game loads it at its first pad poll */
        say("[boot] no XInput module loaded; the intro taps stay off");
        g_xinput_hook_tried = 600;
        return;
    }
    g_xinput_hook_tried = 600;
    for (i = 0; i < 3; i++) {
        if (mods[i]) {
            if (!g_xinput_get_state_orig)
                g_xinput_get_state_orig = (XInputGetStateFn)GetProcAddress(mods[i], "XInputGetState");
            if (!g_xinput_get_caps_orig)
                g_xinput_get_caps_orig = (XInputGetCapsFn)GetProcAddress(mods[i], "XInputGetCapabilities");
        }
    }
    {
        static int diagnosed;
        if (!diagnosed) {
            diagnosed = 1;
            say("[boot] xinput modules %p %p %p; GetState %p, GetCapabilities %p", mods[0], mods[1],
                mods[2], (void *)g_xinput_get_state_orig, (void *)g_xinput_get_caps_orig);
            for (i = 0; i < 3; i++)
                if (mods[i]) boot_patch_exports(mods[i], names[i]);
        }
    }
    base = GetModuleHandleA(NULL);
    dos = (IMAGE_DOS_HEADER *)base;
    if (!base || dos->e_magic != IMAGE_DOS_SIGNATURE) return;
    nt = (IMAGE_NT_HEADERS *)((BYTE *)base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return;
    desc = (IMAGE_IMPORT_DESCRIPTOR *)((BYTE *)base +
        nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT].VirtualAddress);
    for (; desc->Name; desc++) {
        IMAGE_THUNK_DATA *ft;
        const char *dllname = (const char *)base + desc->Name;
        int is_xinput = 0, thunk_index = 0;
        const char *p;
        for (p = dllname; *p && !is_xinput; p++) {
            /* Any xinput DLL name marks the descriptor whose first (and,
               in this exe, only) thunk is XInputGetState, imported by
               ordinal: hook that slot whatever address it resolved to
               (under Wine it need not equal GetProcAddress's answer). */
            static const char needle[] = "xinput";
            int k = 0;
            while (needle[k] &&
                   tolower((unsigned char)p[k]) == needle[k])
                k++;
            if (!needle[k]) is_xinput = 1;
        }
        if (!desc->FirstThunk) continue;
        ft = (IMAGE_THUNK_DATA *)((BYTE *)base + desc->FirstThunk);
        for (; ft->u1.Function; ft++, thunk_index++) {
            DWORD old;
            UINT_PTR slot = ft->u1.Function;
            UINT_PTR want = 0;
            if (is_xinput && thunk_index == 0 && slot != (UINT_PTR)hook_xinput_get_state) {
                g_xinput_get_state_orig = (XInputGetStateFn)slot;
                want = (UINT_PTR)hook_xinput_get_state;
            } else if (g_xinput_get_state_orig && slot == (UINT_PTR)g_xinput_get_state_orig &&
                       slot != (UINT_PTR)hook_xinput_get_state)
                want = (UINT_PTR)hook_xinput_get_state;
            else if (g_xinput_get_caps_orig && slot == (UINT_PTR)g_xinput_get_caps_orig &&
                     slot != (UINT_PTR)hook_xinput_get_caps)
                want = (UINT_PTR)hook_xinput_get_caps;
            if (!want) continue;
            if (!VirtualProtect(&ft->u1.Function, sizeof ft->u1.Function, PAGE_READWRITE, &old)) {
                say("[boot] XInput hook: IAT not writable");
                return;
            }
            {
                int k, recorded = 0;
                for (k = 0; k < g_boot_iat_n; k++)
                    if (g_boot_iat[k].slot == (UINT_PTR *)&ft->u1.Function) recorded = 1;
                if (!recorded && g_boot_iat_n < 8) {
                    g_boot_iat[g_boot_iat_n].slot = (UINT_PTR *)&ft->u1.Function;
                    g_boot_iat[g_boot_iat_n].orig = slot;
                    g_boot_iat_n++;
                }
            }
            ft->u1.Function = want;
            VirtualProtect(&ft->u1.Function, sizeof ft->u1.Function, old, &old);
            say("[boot] XInput hook: %s hooked", want == (UINT_PTR)hook_xinput_get_state
                                                  ? "XInputGetState"
                                                  : "XInputGetCapabilities");
        }
    }
}

/* Restore every XInput export-table and IAT entry patched above
   (called from unhook()). Without this, unloading this copy leaves
   the modules pointing at unloaded hook code. */
void boot_unhook_xinput(void) {
    DWORD old;
    int i;
    if (g_boot_title_hooked) {
        boot_write_word(BOOT_TITLE_SLOT15, BOOT_TITLE_UPDATE_ORIG);
        g_boot_title_hooked = 0;
    }
    g_boot_menu_active = 0; /* the watch thread exits at its next check */
    for (i = 0; i < g_boot_eat_n; i++) {
        if (VirtualProtect(g_boot_eat[i].eat, sizeof(DWORD), PAGE_READWRITE, &old)) {
            *g_boot_eat[i].eat = g_boot_eat[i].orig_rva;
            VirtualProtect(g_boot_eat[i].eat, sizeof(DWORD), old, &old);
        }
    }
    for (i = 0; i < g_boot_iat_n; i++) {
        if (VirtualProtect(g_boot_iat[i].slot, sizeof(UINT_PTR), PAGE_READWRITE, &old)) {
            *g_boot_iat[i].slot = g_boot_iat[i].orig;
            VirtualProtect(g_boot_iat[i].slot, sizeof(UINT_PTR), old, &old);
        }
    }
    if (g_boot_eat_n || g_boot_iat_n) say("[boot] XInput hooks restored (%d exports, %d IAT)", g_boot_eat_n, g_boot_iat_n);
    g_boot_eat_n = 0;
    g_boot_iat_n = 0;
}

/* Stop the boot watch threads and wait for them to leave (called
   from overlay_cleanup): a thread still running this code after the
   module unloads crashes the game. The intro thread can otherwise
   stay asleep in its loop for the full 150 s playlist. */
void boot_quiesce(void) {
    int i;
    if (!g_boot_threads) return;
    InterlockedExchange(&g_boot_user, 1);
    g_intro_active = 0;
    g_boot_menu_active = 0;
    boot_send_enter(0); /* release a tap the intro thread may be holding */
    for (i = 0; i < 500 && g_boot_threads > 0; i++) Sleep(10);
    say(i < 500 ? "[boot] boot threads stopped for unload"
                : "[boot] boot threads still running after 5 s");
}

void maybe_boot_start(void) {
    const char *env;
    int skip, menu;
    HANDLE t;
    if (g_boot_started) return;
    g_boot_started = 1;
    if (boot_done_in_process()) return;
    g_boot_t0 = GetTickCount();
    skip = boot_ini_bool("skip_intro", 1);
    env = getenv("SS_SKIP_INTRO");
    if (env) skip = _stricmp(env, "0") && _stricmp(env, "false") && _stricmp(env, "no") && _stricmp(env, "off");
    menu = boot_ini_bool("boot_to_menu", skip);
    env = getenv("SS_BOOT_TO_MENU");
    if (env) menu = _stricmp(env, "0") && _stricmp(env, "false") && _stricmp(env, "no") && _stricmp(env, "off");
    if (GetModuleHandleA(NULL) != (HMODULE)(UINT_PTR)0x400000) {
        say("[boot] unexpected image base; intro skip and boot_to_menu off");
        return;
    }
    if (!skip && !menu) {
        say("[boot] skip_intro and boot_to_menu off in overlay.ini");
        return;
    }
    if (skip) {
        g_intro_active = 1;
        say("[boot] skip_intro on: pad 0 taps A while the boot movies run");
        InterlockedIncrement(&g_boot_threads);
        t = CreateThread(NULL, 0, boot_intro_watch, NULL, 0, NULL);
        if (t) CloseHandle(t); else InterlockedDecrement(&g_boot_threads);
    }
    if (menu) {
        g_boot_menu_active = 1;
        InterlockedIncrement(&g_boot_threads);
        t = CreateThread(NULL, 0, boot_menu_watch, NULL, 0, NULL);
        if (t) CloseHandle(t); else InterlockedDecrement(&g_boot_threads);
    }
}

