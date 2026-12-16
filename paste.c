/* Extracted from overlay.c; see overlay_internal.h for the parts
   shared with the rest of the overlay. */
#include "overlay_internal.h"

/* ---- Login screen: clipboard paste and prompt-bar keys ------------------- */

#define FE_MANAGER 0x00D64E0Cu /* frontend movie manager singleton */

/* The credentials screen is up: the manager's +0x0C is its movie
   stack (promptbar always at index 1), +0x54 the top index
   (signed -1 before the first push). The credentials movie
   (onlineprofilecreation, or createsave/signin in other flows)
   is on top then; at the main menu the promptbar is on top, in
   a race the Letterbox movie. (mgr+0x14 alone is a stale stack
   slot, not the top.) Sampled live in both states, 2026-12-12. */
static int login_screen_up(void) {
    static const char *const names[] = {"onlineprofile", "createsave", "profilecreation", "signin"};
    DWORD mgr = word(FE_MANAGER);
    DWORD top;
    char name[24];
    int depth, named = 0;
    if (!mgr) return 0;
    depth = (int)word(mgr + 0x54);
    if (depth < 0 || depth > 8) return 0;
    top = word(mgr + 0x0C + 4 * depth);
    if (!top) return 0;
    if (!peek(top + 0x14, name, sizeof name - 1)) return 0;
    name[sizeof name - 1] = 0;
    for (int i = 0; i < (int)(sizeof names / sizeof names[0]) && !named; i++)
        named = !strncmp(name, names[i], strlen(names[i]));
    return named;
}

/* Whether the race frame counter is moving (menus: stopped), without
   race_running's finished-laps check: gates clipboard pasting to
   menus, where the keys cannot steer a car. */
int race_active_now(void) {
    static DWORD last;
    static ULONGLONG moved;
    if (word(RUN_STATE) != RUN_STATE_VTABLE) return 0;
    DWORD race = word(RUN_STATE + 0x10), frame = race ? word(race + 0x1A738) : 0;
    ULONGLONG now = GetTickCount64();
    if (frame != last) moved = now, last = frame;
    int running = frame && now - moved < 400;
    return running;
}

static void type_scan(WORD scan, int up) {
    INPUT in = {0};
    in.type = INPUT_KEYBOARD;
    in.ki.dwFlags = KEYEVENTF_SCANCODE | (up ? KEYEVENTF_KEYUP : 0);
    /* Extended keys (right Alt/Ctrl, arrows, ...) come back from
       MapVirtualKeyEx with the 0xE000 marker; SendInput wants the
       plain scan code plus KEYEVENTF_EXTENDEDKEY for those. */
    if (scan & 0xE000) {
        in.ki.dwFlags |= KEYEVENTF_EXTENDEDKEY;
        in.ki.wScan = (WORD)(scan & 0xFF);
    } else {
        in.ki.wScan = scan;
    }
    SendInput(1, &in, sizeof in);
}


/* Paste the clipboard into the focused text field as synthesized
   keys: the login movie takes no WM_PASTE, and typing a password
   there is slow. Printable ASCII only, at most 32 chars (the fields
   take 16); keys go through VkKeyScanEx for the active layout, so
   each character lands as typed whatever the layout. The keys are
   sent one per few frames by paste_drive(), never with a Sleep in
   this hook: the game polls its keyboard device on this thread
   between frames, so a key held only while the hook sleeps is down
   and up again before the next poll and never registers. */
typedef struct {
    WORD scan;
    int shift;
    int altgr; /* right Alt held with the key (e.g. $ on the hu layout) */
} PasteKey;
/* The whole paste goes out as a burst of key events inside a
   single Present (verified 2026-12-12: the game's keyboard path
   buffers events, so the string lands instantly and exactly —
   repeats included — where per-frame state pacing merged them). */
#define PASTE_SETTLE_FRAMES 1

static PasteKey g_paste_keys[32];
static int g_paste_count, g_paste_index, g_paste_phase; /* 0: modifiers down, 1: key down, 2: key up, 3: gap */
static int g_paste_shift_down, g_paste_char_down, g_paste_altgr_down, g_paste_delay;
static long g_paste_frame, g_paste_until_frame, g_paste_delay_since_frame;
static WORD g_paste_shift_scan, g_paste_altgr_scan;

void paste_text(const char *text) {
    int n = (int)strlen(text);
    if (n > 63) n = 63;
    HKL layout = GetKeyboardLayout(0);
    g_paste_shift_scan = (WORD)MapVirtualKeyExA(VK_SHIFT, MAPVK_VK_TO_VSC_EX, layout);
    /* AltGr is the physical right-Alt key (extended scan, E0 38), not
       a left Ctrl+Alt chord: the game reads DirectInput codes and
       swallows left Ctrl/Alt chords in text fields, which used to
       drop every AltGr character ($ and * on the hu layout). */
    g_paste_altgr_scan = (WORD)MapVirtualKeyExA(VK_RMENU, MAPVK_VK_TO_VSC_EX, layout);
    g_paste_count = 0;
    {
        char skipped[40];
        int sk = 0;
        for (int i = 0; i < n && g_paste_count < 32; i++) {
            unsigned char c = (unsigned char)text[i];
            SHORT scan;
            int mods;
            WORD vk, sc;
            int altgr = 0;
            if (c < 0x20 || c > 0x7E) continue;
            scan = VkKeyScanExA(c, layout);
            if (scan < 0) {
                /* Wine's VkKeyScanEx fails for ( ) on the US layout;
                   fall back to their US positions. */
                if (c == '(') { vk = '9'; mods = 1; }
                else if (c == ')') { vk = '0'; mods = 1; }
                else { if (sk < (int)sizeof skipped - 1) skipped[sk++] = (char)c; continue; }
            } else {
                mods = HIBYTE(scan);
                /* AltGr characters report Ctrl+Alt (6, plus Shift = 7):
                   type those with right Alt held (see above). A lone
                   Ctrl or Alt modifier is a control combination, not a
                   character. */
                if ((mods & 6) == 6) altgr = 1;
                else if (mods & 6) { if (sk < (int)sizeof skipped - 1) skipped[sk++] = (char)c; continue; }
                vk = LOBYTE(scan);
            }
            sc = (WORD)MapVirtualKeyExA(vk, MAPVK_VK_TO_VSC_EX, layout);
            if (!sc) { if (sk < (int)sizeof skipped - 1) skipped[sk++] = (char)c; continue; }
            g_paste_keys[g_paste_count].scan = sc;
            g_paste_keys[g_paste_count].shift = mods & 1;
            g_paste_keys[g_paste_count].altgr = altgr;
            g_paste_count++;
        }
        skipped[sk] = 0;
        if (g_paste_count) {
            g_paste_index = 0;
            g_paste_phase = 0;
            /* Settle before the first keystroke: the game's input
               device reacquires after a focus change and drops keys
               sent in that window (first chars of a paste lost). */
            g_paste_delay = 1;
            g_paste_delay_since_frame = g_paste_frame;
            g_paste_until_frame = g_paste_frame + PASTE_SETTLE_FRAMES;
            say("pasted %d chars from the clipboard (layout %08lx%s%s)", g_paste_count,
                (unsigned long)(UINT_PTR)layout, sk ? ", skipped: " : "", skipped);
        } else if (sk) {
            say("paste: nothing typeable (layout %08lx, skipped: %s)",
                (unsigned long)(UINT_PTR)layout, skipped);
        }
    }
}

void paste_clipboard(void) {
    char text[64];
    int n = 0;
    if (!OpenClipboard(NULL)) return;
    HANDLE h = GetClipboardData(CF_TEXT);
    if (h) {
        const char *p = GlobalLock(h);
        if (p) {
            while (p[n] && n < (int)sizeof text - 1) { text[n] = p[n]; n++; }
            GlobalUnlock(h);
        }
    }
    if (!n) {
        h = GetClipboardData(CF_UNICODETEXT);
        if (h) {
            const wchar_t *p = GlobalLock(h);
            if (p) n = WideCharToMultiByte(CP_ACP, 0, p, -1, text, sizeof text - 1, NULL, NULL);
            if (p) GlobalUnlock(h);
            if (n < 0) n = 0;
        }
    }
    CloseClipboard();
    text[n < 0 ? 0 : n] = 0;
    if (n > 0) paste_text(text);
}

/* Advance the paste; called every frame. Waits for focus and for
   the Ctrl+V chord release (below), then sends the whole queued
   string as one burst of key events in a single frame. */
void paste_drive(void) {
    PasteKey *k;
    g_paste_frame++;
    if (!g_paste_count) return;
    if (!game_has_focus()) {
        k = &g_paste_keys[g_paste_index];
        if (g_paste_char_down) type_scan(k->scan, 1);
        if (g_paste_shift_down) type_scan(g_paste_shift_scan, 1);
        if (g_paste_altgr_down) type_scan(g_paste_altgr_scan, 1);
        g_paste_count = 0;
        g_paste_phase = 0;
        g_paste_char_down = g_paste_shift_down = g_paste_altgr_down = g_paste_delay = 0;
        say("paste aborted (focus lost)");
        return;
    }
    if (g_paste_delay) {
        /* The first keystroke must wait until the user's own
           Ctrl+V chord is fully released: sent while Ctrl is
           still held, it lands as a Ctrl+key control chord and
           the field swallows it (only the first char was lost at
           36 ms timings; the rest typed fine). Physical typing
           has no chord held, which is why it lands at any speed.
           Wait for release (+ one settle frame), capped at
           60 frames. */
        int chord_held = (GetAsyncKeyState(VK_CONTROL) & 0x8000) ||
                         (GetAsyncKeyState(VK_MENU) & 0x8000) ||
                         (GetAsyncKeyState('V') & 0x8000);
        if (chord_held && g_paste_frame - g_paste_delay_since_frame < 60) {
            g_paste_until_frame = g_paste_frame + PASTE_SETTLE_FRAMES;
            return;
        }
        if (g_paste_frame < g_paste_until_frame) return;
        g_paste_delay = 0;
    }
    /* Burst: every queued key event now, in this one frame. */
    while (g_paste_index < g_paste_count) {
        k = &g_paste_keys[g_paste_index++];
        if (k->altgr) type_scan(g_paste_altgr_scan, 0);
        if (k->shift) type_scan(g_paste_shift_scan, 0);
        type_scan(k->scan, 0);
        type_scan(k->scan, 1);
        if (k->shift) type_scan(g_paste_shift_scan, 1);
        if (k->altgr) type_scan(g_paste_altgr_scan, 1);
    }
    g_paste_count = 0;
    g_paste_phase = 0;
    g_paste_index = 0;
}

int paste_in_progress(void) {
    return g_paste_count != 0;
}

#ifdef OVERLAY_DEV
/* Lab-only file-driven key script (overlay.keys next to the DLL). One
   command per line: `tap Key`, `type Text`, `wait MS`, `waitfor MS Screen`. Keys are held for
   300 ms and spaced 900 ms, through the same SendInput path as the login
   paste, so it reaches the game where external injection does not. */
enum { KEY_WAIT, KEY_TAP, KEY_TYPE, KEY_WAITFOR, KEY_DUMP, KEY_SCAN, KEY_REFSCAN };
typedef struct {
    int kind;
    WORD vk;
    DWORD ms;
    char text[64];
} KeyCmd;
static DWORD g_waitfor_start; /* 0 until the current waitfor began */
static KeyCmd g_keys[64];
static int g_key_count, g_key_index, g_key_state; /* 0 idle, 1 delay, 2 held, 3 typing */
static DWORD g_key_until;
static int g_key_frame;

/* Game state file (overlay.state next to the DLL), rewritten about four
   times a second while the dev build runs, so a lab driver reads the
   game's screen with one `cat` instead of a screenshot. The screen names
   are the game's own: the front-end manager's stack of UI movies (slots at
   +0x0C, top index at +0x54, each movie's name at +0x14; the same stack
   pause_menu_open() reads in overlay.c). The text is `key=value` lines:
     phase   title | menu | loading | race | paused (see state_phase)
     time    wall clock of the write (HH:MM:SS.mmm, same as overlay.log)
     frame   Present calls so far (it advances in menus too: if it stops
             the game is hung or loading)
     focus   1 when the game window has input focus (keys only go then)
     screen  the top movie's name ("" if the stack is unreadable)
     stack   every movie, bottom to top, joined with "/"
     race    running | stopped (race_active_now)
     keys    idle | n/total (a key script is running) */
#define STATE_MAX_DEPTH 8
static char g_state_stack[160];
static char g_state_top[32];

static void state_read_stack(void) {
    DWORD mgr = word(0x00D64E0Cu);
    int depth, i, pos = 0;
    g_state_stack[0] = 0;
    g_state_top[0] = 0;
    if (!mgr) return;
    depth = (int)word(mgr + 0x54);
    if (depth < 0 || depth > STATE_MAX_DEPTH) return;
    for (i = 0; i <= depth; i++) {
        DWORD movie = word(mgr + 0x0C + 4 * (DWORD)i);
        char name[32];
        int k;
        if (!movie || !peek(movie + 0x14, name, sizeof name - 1)) continue;
        name[sizeof name - 1] = 0;
        for (k = 0; name[k]; k++)
            if ((unsigned char)name[k] < 0x20 || (unsigned char)name[k] > 0x7E) name[k] = 0;
        if (!name[0]) continue;
        if (pos + (int)strlen(name) + 2 >= (int)sizeof g_state_stack) break;
        pos += snprintf(g_state_stack + pos, sizeof g_state_stack - (size_t)pos, "%s%s", pos ? "/" : "", name);
        strncpy(g_state_top, name, sizeof g_state_top - 1);
        g_state_top[sizeof g_state_top - 1] = 0;
    }
}

/* Research aid: touch overlay.dump next to the DLL and the next frame logs
   every dword of the front-end manager (and of each movie it points to)
   that points at something with a printable name at +0x14, to find where
   the game keeps its menu screens. The file is deleted when done. */
static int printable_name(DWORD p, char *out, int cap) {
    int i;
    if (p < 0x10000u || !peek(p + 0x14, out, (size_t)cap - 1)) return 0;
    out[cap - 1] = 0;
    for (i = 0; out[i]; i++)
        if ((unsigned char)out[i] < 0x20 || (unsigned char)out[i] > 0x7E) return 0;
    return i >= 3;
}

/* `dump <label>` in a key script: log the front-end manager's raw words
   (research: find the field that tells the menu screens apart). */
static void state_raw(const char *label) {
    DWORD mgr = word(0x00D64E0Cu), off;
    char line[200];
    int n;
    say("raw[%s]: FE manager %08lX", label, (unsigned long)mgr);
    if (!mgr) return;
    for (off = 0; off < 0x100; off += 0x20) {
        n = 0;
        n += snprintf(line + n, sizeof line - (size_t)n, "raw[%s] +%03lX:", label, (unsigned long)off);
        for (int k = 0; k < 8; k++) n += snprintf(line + n, sizeof line - (size_t)n, " %08lX", (unsigned long)word(mgr + off + 4 * (DWORD)k));
        say("%s", line);
    }
}

/* `scan <label>` in a key script: list the distinct names starting "FE_"
   that sit in the game's private memory right now (research: which UI
   movies are alive on which screen). */
static void state_scan(const char *label) {
    MEMORY_BASIC_INFORMATION mbi;
    BYTE *addr = (BYTE *)0x10000;
    char seen[64][48];
    int nseen = 0, i;
    ULONGLONG started = GetTickCount64();
    while (addr < (BYTE *)0x7FFE0000 && VirtualQuery(addr, &mbi, sizeof mbi) == sizeof mbi) {
        BYTE *base = (BYTE *)mbi.BaseAddress;
        SIZE_T size = mbi.RegionSize;
        if (mbi.State == MEM_COMMIT && (mbi.Protect & (PAGE_READWRITE | PAGE_READONLY | PAGE_EXECUTE_READWRITE)) &&
            !(mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS)) && size < 0x10000000u) {
            SIZE_T k;
            for (k = 0; k + 8 < size; k++) {
                if (base[k] == 'F' && base[k + 1] == 'E' && base[k + 2] == '_' && (k == 0 || base[k - 1] == 0)) {
                    char name[48];
                    int n = 0, dup = 0;
                    while (n < 47 && k + 3 + (SIZE_T)n < size && (isalnum(base[k + (SIZE_T)n]) || base[k + (SIZE_T)n] == '_')) {
                        name[n] = (char)base[k + (SIZE_T)n];
                        n++;
                    }
                    name[n] = 0;
                    if (n < 5 || (k + (SIZE_T)n < size && base[k + (SIZE_T)n] != 0)) continue;
                    for (i = 0; i < nseen; i++)
                        if (!strcmp(seen[i], name)) dup = 1;
                    if (!dup && nseen < 64) strcpy(seen[nseen++], name);
                }
            }
        }
        addr = base + size;
        if (GetTickCount64() - started > 8000) break;
    }
    say("scan[%s]: %d names in %lu ms", label, nseen, (unsigned long)(GetTickCount64() - started));
    for (i = 0; i < nseen; i++) say("scan[%s]: %s", label, seen[i]);
}

/* `refscan <label>` in a key script: find the game's screen-name strings
   (the FE_ table: FE_main_menu, FE_lobby...), then every aligned word in
   private memory that points at one of them, and log "location -> name".
   Diffing two labels shows which location follows the current screen. */
static void state_refscan(const char *label) {
    static const char *const names[] = {"FE_title_screen", "FE_main_menu", "FE_online_play", "FE_lobby", "FE_quick_play",
                                        "FE_start_game", "FE_create_match", "FE_vehicle_select", "FE_event_select",
                                        "FE_episode_select", "FE_quick_match", "FE_popup", "FE_options", "FE_Press_Start"};
    enum { N = sizeof names / sizeof names[0] };
    DWORD where[N][4];
    int count[N], i, hits = 0;
    MEMORY_BASIC_INFORMATION mbi;
    BYTE *addr;
    ULONGLONG started = GetTickCount64();
    memset(count, 0, sizeof count);
    for (int pass = 0; pass < 2; pass++) {
        addr = (BYTE *)0x10000;
        while (addr < (BYTE *)0x7FFE0000 && VirtualQuery(addr, &mbi, sizeof mbi) == sizeof mbi) {
            BYTE *base = (BYTE *)mbi.BaseAddress;
            SIZE_T size = mbi.RegionSize, k;
            if (mbi.State == MEM_COMMIT && (mbi.Protect & (PAGE_READWRITE | PAGE_READONLY | PAGE_EXECUTE_READWRITE)) &&
                !(mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS)) && size < 0x10000000u) {
                if (pass == 0) {
                    for (k = 1; k + 24 < size; k++) {
                        if (base[k] != 'F' || base[k + 1] != 'E' || base[k + 2] != '_' || base[k - 1] != 0) continue;
                        for (i = 0; i < N; i++) {
                            size_t len = strlen(names[i]);
                            if (count[i] < 4 && !memcmp(base + k, names[i], len + 1)) where[i][count[i]++] = (DWORD)(UINT_PTR)(base + k);
                        }
                    }
                } else {
                    for (k = 0; k + 4 <= size; k += 4) {
                        DWORD v = *(DWORD *)(base + k);
                        if (v < 0x10000u) continue;
                        for (i = 0; i < N; i++) {
                            int j;
                            for (j = 0; j < count[i]; j++)
                                if (v == where[i][j] && hits < 80) {
                                    hits++;
                                    say("refscan[%s]: %08lX -> %s", label, (unsigned long)(UINT_PTR)(base + k), names[i]);
                                }
                        }
                    }
                }
            }
            addr = base + size;
            if (GetTickCount64() - started > 15000) break;
        }
    }
    say("refscan[%s]: %d refs in %lu ms", label, hits, (unsigned long)(GetTickCount64() - started));
}

static void state_dump(void) {
    char path[MAX_PATH], name[40];
    DWORD mgr = word(0x00D64E0Cu), off;
    snprintf(path, sizeof path, "%s\\overlay.dump", g_dir);
    if (GetFileAttributesA(path) == INVALID_FILE_ATTRIBUTES) return;
    DeleteFileA(path);
    say("dump: FE manager at %08lX, depth %d", (unsigned long)mgr, mgr ? (int)word(mgr + 0x54) : -1);
    for (off = 0; mgr && off < 0x200; off += 4) {
        DWORD v = word(mgr + off);
        if (printable_name(v, name, sizeof name)) say("dump: mgr+%03lX -> %08lX name \"%s\"", (unsigned long)off, (unsigned long)v, name);
        else if (v >= 0x10000u && v < 0x7FFF0000u && off >= 0x58) {
            DWORD o2;
            for (o2 = 0; o2 < 0x80; o2 += 4) {
                DWORD v2 = word(v + o2);
                if (printable_name(v2, name, sizeof name)) say("dump: mgr+%03lX -> %08lX +%02lX -> %08lX name \"%s\"", (unsigned long)off, (unsigned long)v, (unsigned long)o2, (unsigned long)v2, name);
            }
        }
    }
    say("dump: done");
}

static int state_has(const char *want);

/* A coarse phase from the movie stack (read just before): the menus, the
   lobby and the online screens all show "onlinecountdown/promptbar", so
   menu covers every one of them; the server's /api/v1/state says whether a
   player is in a lobby. */
static const char *state_phase(void) {
    if (state_has("pause")) return "paused";
    if (race_active_now()) return "race";
    if (state_has("FE_Press_Start")) return "title";
    if (!g_state_stack[0]) return "loading";
    return "menu";
}

static void state_write(void) {
    char path[MAX_PATH], tmp[MAX_PATH], keys[32], text[512];
    SYSTEMTIME t;
    FILE *f;
    int n;
    static char last_stack[sizeof g_state_stack];
    state_read_stack();
    if (strcmp(last_stack, g_state_stack)) {
        say("screen: %s", g_state_stack[0] ? g_state_stack : "(none)");
        strcpy(last_stack, g_state_stack);
    }
    if (g_key_state == 0)
        strcpy(keys, "idle");
    else
        snprintf(keys, sizeof keys, "%d/%d", g_key_index, g_key_count);
    GetLocalTime(&t);
    n = snprintf(text, sizeof text,
                 "time=%02d:%02d:%02d.%03d\nframe=%d\nfocus=%d\nphase=%s\nscreen=%s\nstack=%s\nrace=%s\nkeys=%s\n",
                 t.wHour, t.wMinute, t.wSecond, t.wMilliseconds, g_key_frame, game_has_focus(), state_phase(),
                 g_state_top, g_state_stack, race_active_now() ? "running" : "stopped", keys);
    if (n <= 0 || n >= (int)sizeof text) return;
    snprintf(path, sizeof path, "%s\\overlay.state", g_dir);
    snprintf(tmp, sizeof tmp, "%s\\overlay.state.tmp", g_dir);
    f = fopen(tmp, "wb");
    if (!f) return;
    fwrite(text, 1, (size_t)n, f);
    fclose(f);
    /* Replace in one step: a reader never sees a half-written file. */
    if (!MoveFileExA(tmp, path, MOVEFILE_REPLACE_EXISTING)) DeleteFileA(tmp);
}

/* Whether the current stack contains `want` (case-insensitive substring of
   the "/"-joined names). */
static int state_has(const char *want) {
    char hay[sizeof g_state_stack], needle[64];
    int i;
    for (i = 0; g_state_stack[i] && i < (int)sizeof hay - 1; i++) hay[i] = (char)tolower((unsigned char)g_state_stack[i]);
    hay[i] = 0;
    for (i = 0; want[i] && i < (int)sizeof needle - 1; i++) needle[i] = (char)tolower((unsigned char)want[i]);
    needle[i] = 0;
    return needle[0] && strstr(hay, needle) != NULL;
}

static WORD keys_vk(const char *s) {
    if (!_stricmp(s, "Return") || !_stricmp(s, "Enter")) return VK_RETURN;
    if (!_stricmp(s, "Right")) return VK_RIGHT;
    if (!_stricmp(s, "Left")) return VK_LEFT;
    if (!_stricmp(s, "Up")) return VK_UP;
    if (!_stricmp(s, "Down")) return VK_DOWN;
    if (!_stricmp(s, "Escape") || !_stricmp(s, "Esc")) return VK_ESCAPE;
    if (!_stricmp(s, "Space")) return VK_SPACE;
    if (!_stricmp(s, "Tab")) return VK_TAB;
    if (!_stricmp(s, "Backspace") || !_stricmp(s, "Back")) return VK_BACK;
    if (!_stricmp(s, "Delete")) return VK_DELETE;
    if (!_stricmp(s, "F11")) return VK_F11;
    if (s[0] && !s[1]) return (WORD)toupper((unsigned char)s[0]);
    if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) return (WORD)strtoul(s + 2, NULL, 16);
    return (WORD)strtoul(s, NULL, 10);
}

static void keys_send(WORD vk, int up) {
    HKL layout = GetKeyboardLayout(0);
    WORD sc = (WORD)MapVirtualKeyExA(vk, MAPVK_VK_TO_VSC_EX, layout);
    INPUT in;
    if (!sc) return;
    memset(&in, 0, sizeof in);
    in.type = INPUT_KEYBOARD;
    in.ki.dwFlags = KEYEVENTF_SCANCODE | (up ? KEYEVENTF_KEYUP : 0);
    if (sc & 0xE000) {
        in.ki.dwFlags |= KEYEVENTF_EXTENDEDKEY;
        in.ki.wScan = (WORD)(sc & 0xFF);
    } else {
        in.ki.wScan = sc;
    }
    SendInput(1, &in, sizeof in);
}

static void keys_load(void) {
    char path[MAX_PATH], buf[2048];
    FILE *f;
    int n, i = 0;
    snprintf(path, sizeof path, "%s\\overlay.keys", g_dir);
    if (GetFileAttributesA(path) == INVALID_FILE_ATTRIBUTES) return;
    f = fopen(path, "rb");
    if (!f) return;
    n = (int)fread(buf, 1, sizeof buf - 1, f);
    fclose(f);
    DeleteFileA(path);
    buf[n < 0 ? 0 : n] = 0;
    g_key_count = 0;
    while (buf[i] && g_key_count < 64) {
        char line[160];
        int k = 0, a, b;
        while (buf[i] && buf[i] != '\n' && k < (int)sizeof line - 1) line[k++] = buf[i++];
        if (buf[i] == '\n') i++;
        line[k] = 0;
        a = 0;
        while (line[a] == ' ' || line[a] == '\t') a++;
        b = k;
        while (b > a && (line[b - 1] == '\r' || line[b - 1] == ' ' || line[b - 1] == '\t')) b--;
        line[b] = 0;
        if (!line[a] || line[a] == '#') continue;
        if (!strncmp(line + a, "wait ", 5) || !strncmp(line + a, "wait\t", 5)) {
            g_keys[g_key_count].kind = KEY_WAIT;
            g_keys[g_key_count].ms = (DWORD)atoi(line + a + 5);
            g_key_count++;
        } else if (!strncmp(line + a, "waitfor ", 8)) {
            /* waitfor <timeout_ms> <screen text>: hold the script until a
               movie name on the stack contains the text; if the timeout
               passes first the script stops (no blind keys after it). */
            char *end;
            g_keys[g_key_count].kind = KEY_WAITFOR;
            g_keys[g_key_count].ms = (DWORD)strtoul(line + a + 8, &end, 10);
            while (*end == ' ' || *end == '	') end++;
            strncpy(g_keys[g_key_count].text, end, sizeof g_keys[g_key_count].text - 1);
            g_keys[g_key_count].text[sizeof g_keys[g_key_count].text - 1] = 0;
            g_key_count++;
        } else if (!strncmp(line + a, "dump ", 5)) {
            g_keys[g_key_count].kind = KEY_DUMP;
            strncpy(g_keys[g_key_count].text, line + a + 5, sizeof g_keys[g_key_count].text - 1);
            g_keys[g_key_count].text[sizeof g_keys[g_key_count].text - 1] = 0;
            g_key_count++;
        } else if (!strncmp(line + a, "scan ", 5)) {
            g_keys[g_key_count].kind = KEY_SCAN;
            strncpy(g_keys[g_key_count].text, line + a + 5, sizeof g_keys[g_key_count].text - 1);
            g_keys[g_key_count].text[sizeof g_keys[g_key_count].text - 1] = 0;
            g_key_count++;
        } else if (!strncmp(line + a, "refscan ", 8)) {
            g_keys[g_key_count].kind = KEY_REFSCAN;
            strncpy(g_keys[g_key_count].text, line + a + 8, sizeof g_keys[g_key_count].text - 1);
            g_keys[g_key_count].text[sizeof g_keys[g_key_count].text - 1] = 0;
            g_key_count++;
        } else if (!strncmp(line + a, "tap ", 4)) {
            const char *p = line + a + 4;
            while (*p == ' ' || *p == '\t') p++;
            g_keys[g_key_count].kind = KEY_TAP;
            g_keys[g_key_count].vk = keys_vk(p);
            g_key_count++;
        } else if (!strncmp(line + a, "type ", 5)) {
            const char *p = line + a + 5;
            while (*p == ' ' || *p == '\t') p++;
            g_keys[g_key_count].kind = KEY_TYPE;
            strncpy(g_keys[g_key_count].text, p, sizeof g_keys[g_key_count].text - 1);
            g_keys[g_key_count].text[sizeof g_keys[g_key_count].text - 1] = 0;
            g_key_count++;
        } else {
            say("keys: ignored line: %.40s", line + a);
        }
    }
    if (g_key_count) {
        g_key_index = 0;
        g_key_state = 1;
        g_key_until = GetTickCount() + 100;
        say("keys: loaded %d commands", g_key_count);
    }
}

void keys_drive(void) {
    DWORD now = GetTickCount();
    g_key_frame++;
    if (g_key_frame % 15 == 0) state_write();
    if (g_key_frame % 15 == 7) state_dump();
    if (g_key_state == 0) {
        if (g_key_frame % 10 == 0) keys_load();
        return;
    }
    if (!game_has_focus()) return;
    if (g_key_state == 1) {
        KeyCmd *c;
        if ((LONG)(now - g_key_until) < 0) return;
        if (g_key_index >= g_key_count) {
            g_key_state = 0;
            say("keys: script done");
            return;
        }
        c = &g_keys[g_key_index];
        if (c->kind == KEY_WAIT) {
            g_key_index++;
            g_key_until = now + c->ms;
            return;
        }
        if (c->kind == KEY_WAITFOR) {
            if (!g_waitfor_start) g_waitfor_start = now ? now : 1;
            state_read_stack();
            if (state_has(c->text)) {
                say("keys: waitfor \"%s\" met after %lu ms (stack %s)", c->text,
                    (unsigned long)(now - g_waitfor_start), g_state_stack);
                g_waitfor_start = 0;
                g_key_index++;
            } else if (now - g_waitfor_start >= c->ms) {
                say("keys: waitfor \"%s\" timed out after %lu ms (stack %s); script stopped", c->text,
                    (unsigned long)c->ms, g_state_stack);
                g_waitfor_start = 0;
                g_key_state = 0;
            }
            return;
        }
        if (c->kind == KEY_REFSCAN) {
            state_refscan(c->text);
            g_key_index++;
            return;
        }
        if (c->kind == KEY_SCAN) {
            state_scan(c->text);
            g_key_index++;
            return;
        }
        if (c->kind == KEY_DUMP) {
            state_raw(c->text);
            g_key_index++;
            return;
        }
        if (c->kind == KEY_TAP) {
            keys_send(c->vk, 0);
            g_key_state = 2;
            g_key_until = now + 300;
            say("keys: tap vk=%u", (unsigned)c->vk);
            return;
        }
        paste_text(c->text);
        g_key_state = 3;
        g_key_until = now + 400;
        say("keys: type %d chars", (int)strlen(c->text));
        return;
    }
    if (g_key_state == 2) {
        if ((LONG)(now - g_key_until) < 0) return;
        keys_send(g_keys[g_key_index].vk, 1);
        g_key_index++;
        g_key_state = 1;
        g_key_until = now + 900;
        return;
    }
    if (g_key_state == 3) {
        if (paste_in_progress() || (LONG)(now - g_key_until) < 0) return;
        g_key_index++;
        g_key_state = 1;
        g_key_until = now + 500;
    }
}
#endif
