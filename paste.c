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

/* The start countdown (all builds): the prompt bar shows the game starting
   in 5..1 and the root movie's SetCountdown receives the seconds left on
   every frame of the lobby countdown. The overlay brings the game window
   to the front when the countdown is at 5 s and again when the race
   starts (overlay.c). The Scaleform movie vtable at 0x00C41CF4 is shared
   by every UI movie; the dev UI capture wraps these same two slots for
   its own record, release builds wrap them only for this watcher. */
static volatile LONG g_countdown_focus;        /* set once when the countdown reaches 5 */
static volatile LONG g_countdown_seconds = -1; /* last SetCountdown value */
static volatile LONG g_countdown_text = -1;    /* last gamestartCount digit, -1 other */

static int variant_number(const void *v, double *out) {
    if (!v || IsBadReadPtr(v, 16)) return 0;
    const DWORD *w = (const DWORD *)v;
    if ((w[0] & 0x7F) != 3) return 0;
    *out = *(const double *)(w + 2);
    return 1;
}

static int variant_text(const void *v, char *out, size_t cap) {
    if (!v || IsBadReadPtr(v, 16)) return 0;
    const DWORD *w = (const DWORD *)v;
    if ((w[0] & 0x7F) != 4 || !w[2] || IsBadReadPtr((const void *)(UINT_PTR)w[2], 1)) return 0;
    snprintf(out, cap, "%s", (const char *)(UINT_PTR)w[2]);
    return 1;
}

static void countdown_watch_set(const char *path, const void *value) {
    if (!path || IsBadReadPtr(path, 1) ||
        !strstr(path, "mc_gameStarts.mc_countDown.txt_gamestartCount.text"))
        return;
    char text[16];
    if (!variant_text(value, text, sizeof text)) return;
    int d = text[0] >= '0' && text[0] <= '9' && !text[1] ? text[0] - '0' : -1;
    LONG prev = InterlockedExchange(&g_countdown_text, d);
    if (d == 5 && prev != 5) InterlockedExchange(&g_countdown_focus, 1);
}

static void countdown_watch_invoke(const char *name, const void *args, int n) {
    if (!name || n < 1 || !args || strcmp(name, "_root.SetCountdown") != 0) return;
    double seconds;
    if (!variant_number(args, &seconds) || !isfinite(seconds)) return;
    int secs = (int)(seconds + 0.5);
    if (secs < 0 || secs > 300) return;
    LONG prev = InterlockedExchange(&g_countdown_seconds, secs);
    if (secs == 5 && prev > 5) InterlockedExchange(&g_countdown_focus, 1);
    if (secs > 5) InterlockedExchange(&g_countdown_text, -1); /* re-arm the text edge */
}

int countdown_focus_take(void) {
    return InterlockedExchange(&g_countdown_focus, 0) != 0;
}

void countdown_watch_race_start(void) {
    InterlockedExchange(&g_countdown_text, -1);
    InterlockedExchange(&g_countdown_seconds, -1);
}

#ifdef OVERLAY_DEV
void countdown_watch_install(void) { /* installed with the dev UI capture (ui_install) */ }

/* Lab-only file-driven key script (overlay.keys next to the DLL). One
   command per line: `tap Key`, `type Text`, `wait MS`, `waitfor MS Screen`,
   `goto Target [timeout_ms]`, `signin Username Password`. Keys are held for
   300 ms and spaced 900 ms, through the same SendInput path as the login
   paste, so it reaches the game where external injection does not. */
enum { KEY_WAIT, KEY_TAP, KEY_TYPE, KEY_WAITFOR, KEY_DUMP, KEY_SCAN, KEY_REFSCAN, KEY_TABLE, KEY_MOVIE, KEY_GOTO,
       KEY_BACKSPACES };
typedef struct {
    int kind;
    WORD vk;
    DWORD ms;
    char text[64];
} KeyCmd;
static DWORD g_waitfor_start; /* 0 until the current waitfor began */
#define KEYS_MAX 512 /* signin expands to several commands */
static KeyCmd g_keys[KEYS_MAX];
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

/* `table <label>` in a key script: walk the front-end manager's movie
   table (manager +0x08, one pointer per registered movie; see
   docs/game-internals.md "The frontend movie manager") and log each slot's
   object, its name (+0x14) and its first words, to find which field says a
   screen is up. Diff two labels. */
static void state_table(const char *label) {
    DWORD mgr = word(0x00D64E0Cu), tbl, i;
    char name[40], line[220];
    if (!mgr) return;
    tbl = word(mgr + 0x08);
    say("table[%s]: manager %08lX table %08lX", label, (unsigned long)mgr, (unsigned long)tbl);
    if (tbl < 0x10000u) return;
    for (i = 0; i < 48; i++) {
        DWORD obj = word(tbl + 4 * i);
        int n = 0, k;
        if (obj < 0x10000u) {
            say("table[%s]: %02lu -", label, (unsigned long)i);
            continue;
        }
        if (!printable_name(obj, name, sizeof name)) strcpy(name, "?");
        n += snprintf(line + n, sizeof line - (size_t)n, "table[%s]: %02lu %08lX %-22s", label, (unsigned long)i, (unsigned long)obj, name);
        for (k = 0; k < 6; k++) n += snprintf(line + n, sizeof line - (size_t)n, " %08lX", (unsigned long)word(obj + 4 * (DWORD)k));
        say("%s", line);
    }
}

/* `movie <label>`: find the Scaleform movie object behind the prompt bar
   (the manager table's slot 0): any word in the bar object, or one level
   below, that points at an object whose vtable has code at +0x2C (the
   setter) and +0x48 (Invoke). Logs each candidate with its vtable and the
   two function addresses, to hook them. */
static int code_ptr(DWORD v) { return v >= 0x401000u && v < 0xB00000u; }
static void state_movie(const char *label) {
    DWORD mgr = word(0x00D64E0Cu), tbl, bar, i, j;
    if (!mgr) return;
    tbl = word(mgr + 0x08);
    bar = tbl >= 0x10000u ? word(tbl) : 0;
    say("movie[%s]: bar %08lX", label, (unsigned long)bar);
    if (bar < 0x10000u) return;
    for (i = 0; i < 0x1B8 / 4; i++) {
        DWORD p = word(bar + 4 * i), vt;
        if (p < 0x10000u || p == bar) continue;
        for (j = 0; j < 2; j++) {
            DWORD o = j ? word(p + 4) : p, v;
            if (o < 0x10000u) continue;
            vt = word(o);
            if (vt < 0x400000u || vt > 0xE00000u) continue;
            v = word(vt + 0x2C);
            if (code_ptr(v) && code_ptr(word(vt + 0x48)))
                say("movie[%s]: bar+%03lX%s -> obj %08lX vtable %08lX +2C %08lX +48 %08lX", label,
                    (unsigned long)(4 * i), j ? "+4" : "", (unsigned long)o, (unsigned long)vt,
                    (unsigned long)v, (unsigned long)word(vt + 0x48));
        }
    }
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

/* The front-end layer manager at 0x00D64E04 has a stack of active layer
   ids (+0x24 count, +0x28 array) and a table of screen objects (+0x04,
   0x98-byte entries, object pointer at +0x94).  The 3D menu screens own a
   System::UI::cDynamicMenu (vptr 0xBABBB4); its config object (+0x88)
   points back to the screen at +0x04 (or to cNewQuickPlay's embedded
   member).  cDynamicMenu::GetMenuPosition() (0x44EA00) returns the newest
   queued index (+0x60 count, +0x64 array) or the base index +0x58; +0x7C
   is the item count.  Each screen stores its menu object (or a pointer to
   it) inside its own object, so locate only the active screen's menu:
   scanning all process memory for the vtable froze every menu transition
   for about a second. */
typedef struct { DWORD obj, cfg, owner; } MenuRef;
static MenuRef g_menus[64];
static int g_menu_n;

static void menu_note(DWORD o) {
    DWORD cfg, owner;
    int i;
    if (o < 0x10000u || word(o) != 0x00BABBB4u) return;
    cfg = word(o + 0x88);
    if (cfg < 0x10000u) return;
    owner = word(cfg + 4);
    if (owner < 0x10000u) return;
    for (i = 0; i < g_menu_n; i++) {
        if (g_menus[i].obj == o) {
            g_menus[i].cfg = cfg;
            g_menus[i].owner = owner;
            return;
        }
    }
    if (g_menu_n >= (int)(sizeof g_menus / sizeof g_menus[0])) return;
    g_menus[g_menu_n].obj = o;
    g_menus[g_menu_n].cfg = cfg;
    g_menus[g_menu_n].owner = owner;
    g_menu_n++;
}

/* Find the embedded cDynamicMenu object(s) or menu pointer(s) in the active
   front-end screen object.  The documented menu offsets are +0x140/+0x1B0
   (cMainMenu, cNewQuickPlay), so the first 0x400 bytes are enough; each
   word stays a safe `word()` read across the end of the allocation. */
static void menu_probe_active(DWORD active) {
    DWORD off, v;
    for (off = 0; off < 0x400u; off += 4) {
        v = word(active + off);
        if (v == 0x00BABBB4u)
            menu_note(active + off);
        else if (v >= 0x10000u && v < 0x7FFF0000u && word(v) == 0x00BABBB4u)
            menu_note(v);
    }
}

/* Owner pointer of the active screen's live cDynamicMenu config.  Most
   screens own theirs directly (config +4 = screen).  cNewQuickPlay
   (0xBAFD34) embeds two menu components: +0x1B0 for the game-mode menu
   (state +0x240 == 0) and +0x140 for the track menu (state == 1); their
   configs point at those member addresses.  The front-end manager's
   layer table still names the screen at +0x94. */
static DWORD menu_owner_for(DWORD active) {
    if (word(active) == 0x00BAFD34u) return active + (word(active + 0x240u) ? 0x140u : 0x1B0u);
    return active;
}

/* Index of the highlighted item on the active 3D menu, or -1.  *count is
   the menu's item count when known. */
static int menu_read(int *count) {
    DWORD fm, tbl, stk, scnt, id, active, want;
    int i, solo = -1, solo_n = 0;
    *count = 0;
    fm = word(0x00D64E04u);
    if (fm < 0x10000u) return -1;
    scnt = word(fm + 0x24);
    stk = word(fm + 0x28);
    tbl = word(fm + 0x04);
    if (scnt < 1 || scnt > 16 || stk < 0x10000u || tbl < 0x10000u) return -1;
    id = word(stk + 4 * (scnt - 1));
    if (id >= 0x40) return -1;
    active = word(tbl + id * 0x98 + 0x94);
    if (active < 0x10000u) return -1;
    want = menu_owner_for(active);
    if (word(active) == 0x00BAFD34u) {
        DWORD o = want, cfg = word(o + 0x88), val, qn, arr;
        if (word(o) == 0x00BABBB4u && cfg >= 0x10000u && word(o + 0x88) == cfg &&
            word(cfg + 4) == o) {
            qn = word(o + 0x60);
            arr = word(o + 0x64);
            if (qn > 0 && qn <= 3 && arr >= 0x10000u) val = word(arr + 4 * (qn - 1));
            else val = word(o + 0x58);
            *count = (int)word(o + 0x7c);
            return (int)val;
        }
    }
    menu_probe_active(active);
    for (i = 0; i < g_menu_n;) {
        DWORD o = g_menus[i].obj, cfg = g_menus[i].cfg, owner = g_menus[i].owner, val, qn, arr;
        if (word(o) != 0x00BABBB4u || word(o + 0x88) != cfg || word(cfg + 4) != owner) {
            g_menus[i] = g_menus[--g_menu_n]; /* drop a stale screen's menu */
            continue;
        }
        if (owner != want) {
            /* Fall back to a single menu owned by an embedded member for
               screen classes not listed in menu_owner_for. */
            if (owner > active && owner < active + 0x400u) {
                solo = i;
                solo_n++;
            }
            i++;
            continue;
        }
        qn = word(o + 0x60);
        arr = word(o + 0x64);
        if (qn > 0 && qn <= 3 && arr >= 0x10000u) val = word(arr + 4 * (qn - 1));
        else val = word(o + 0x58);
        *count = (int)word(o + 0x7c);
        return (int)val;
    }
    if (solo_n == 1 && want == active) {
        DWORD o = g_menus[solo].obj, qn = word(o + 0x60), arr = word(o + 0x64), val;
        if (qn > 0 && qn <= 3 && arr >= 0x10000u) val = word(arr + 4 * (qn - 1));
        else val = word(o + 0x58);
        *count = (int)word(o + 0x7c);
        return (int)val;
    }
    return -1;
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

/* UI capture (dev build): every Scaleform movie in the game shares one
   vtable (0xC41CF4); its slot +0x2C sets a path to a value (3 args, ret 12)
   and slot +0x48 invokes a function (4 args, ret 16). Wrapping both and
   keeping the latest value per path (and the args of each Invoke) mirrors
   everything the C++ writes into any screen: menu text, lobby rows,
   countdowns. overlay.ui lists them (see ui_write). Value layout, as the
   game's own callers use it: type at +0 (2 bool, 3 number = double at +8,
   4 string = char* at +8). */
#define UI_MAX 768
typedef struct {
    char key[96];
    char val[160];
    DWORD movie;
    DWORD frame;
    DWORD count;
} UiEntry;
static UiEntry g_ui[UI_MAX];
static int g_ui_n, g_ui_dirty;
static DWORD g_ui_movies[64];
static CRITICAL_SECTION g_ui_cs;
static int g_ui_cs_ready, g_ui_installed;
static volatile LONG g_ui_inflight;
typedef int(__fastcall *ui_set_fn)(void *, void *, const char *, const void *, int);
typedef int(__fastcall *ui_inv_fn)(void *, void *, const char *, void *, const void *, int);
static ui_set_fn g_ui_set_orig;
static ui_inv_fn g_ui_inv_orig;

static int ui_movie_index(DWORD m) {
    int i;
    for (i = 0; i < 64 && g_ui_movies[i]; i++)
        if (g_ui_movies[i] == m) return i;
    if (i < 64) g_ui_movies[i] = m;
    return i;
}

static void ui_format(const void *v, char *out, size_t cap) {
    const DWORD *w = (const DWORD *)v;
    char *c;
    out[0] = 0;
    if (!v || IsBadReadPtr(v, 16)) return;
    switch (w[0] & 0x7F) {
    case 2: snprintf(out, cap, "%s", w[2] ? "true" : "false"); break;
    case 3: snprintf(out, cap, "%g", *(const double *)(w + 2)); break;
    case 4:
        if (w[2] && !IsBadReadPtr((const void *)(UINT_PTR)w[2], 1)) snprintf(out, cap, "%s", (const char *)(UINT_PTR)w[2]);
        break;
    default: snprintf(out, cap, "<type %lu>", (unsigned long)(w[0] & 0x7F));
    }
    for (c = out; *c; c++)
        if (*c == '\n' || *c == '\r') *c = ' ';
}

static void ui_note(DWORD movie, const char *key, const char *val) {
    int i;
    if (!key || IsBadReadPtr(key, 1)) return;
    EnterCriticalSection(&g_ui_cs);
    for (i = 0; i < g_ui_n; i++)
        if (g_ui[i].movie == movie && !strncmp(g_ui[i].key, key, sizeof g_ui[i].key - 1)) break;
    if (i == g_ui_n) {
        if (g_ui_n >= UI_MAX) {
            LeaveCriticalSection(&g_ui_cs);
            return;
        }
        g_ui_n++;
        memset(&g_ui[i], 0, sizeof g_ui[i]);
        strncpy(g_ui[i].key, key, sizeof g_ui[i].key - 1);
        g_ui[i].movie = movie;
    }
    if (strncmp(g_ui[i].val, val, sizeof g_ui[i].val - 1)) g_ui_dirty = 1;
    strncpy(g_ui[i].val, val, sizeof g_ui[i].val - 1);
    g_ui[i].frame = (DWORD)g_key_frame;
    g_ui[i].count++;
    LeaveCriticalSection(&g_ui_cs);
}

static int __fastcall ui_set_hook(void *self, void *edx, const char *path, const void *value, int type) {
    char val[160];
    int r;
    InterlockedIncrement(&g_ui_inflight);
    countdown_watch_set(path, value);
    ui_format(value, val, sizeof val);
    ui_note((DWORD)(UINT_PTR)self, path, val);
    r = g_ui_set_orig(self, edx, path, value, type);
    InterlockedDecrement(&g_ui_inflight);
    return r;
}

/* Invoke names whose first argument says which row/slot/item they are
   for: each gets its own entry instead of overwriting one. */
static int ui_indexed(const char *name) {
    return strstr(name, "SetupPlayer") || strstr(name, "VoipStatus") || strstr(name, "SetActive") ||
           strstr(name, "SetTrack") || strstr(name, "SetNew");
}

/* Every change of the countdown, as the game sets it, appended to
   countdown.log beside the game, and overlay.state rewritten on the next
   frame: the state file alone is only written every 15 frames and keeps one
   value. Per movie, since more than one can call SetCountdown. */
static volatile LONG g_state_now;

static void countdown_log(DWORD movie, const char *val) {
    static struct {
        DWORD movie;
        char val[64];
    } last[8];
    static int used, next, lines;
    static FILE *file;
    char now[64], path[MAX_PATH];
    SYSTEMTIME t;
    int i;
    snprintf(now, sizeof now, "%s", val);
    EnterCriticalSection(&g_ui_cs);
    for (i = 0; i < used && last[i].movie != movie; i++) {}
    if (i == used) { /* a new movie with every lobby: the oldest makes way */
        if (used < 8)
            used++;
        else
            i = next = (next + 1) % 8;
        last[i].movie = movie;
        last[i].val[0] = 0;
    }
    if (strcmp(last[i].val, now) && lines < 20000) {
        strcpy(last[i].val, now);
        if (!file) {
            snprintf(path, sizeof path, "%s\\countdown.log", g_dir);
            file = fopen(path, "w");
        }
        if (file) {
            GetLocalTime(&t);
            fprintf(file, "%02u:%02u:%02u.%03u frame=%d movie=%08lx %s\n", t.wHour, t.wMinute, t.wSecond,
                    t.wMilliseconds, g_key_frame, movie, now);
            fflush(file);
            lines++;
        }
        InterlockedExchange(&g_state_now, 1);
    }
    LeaveCriticalSection(&g_ui_cs);
}

static int __fastcall ui_inv_hook(void *self, void *edx, const char *name, void *ret, const void *args, int n) {
    char val[160], one[64], key[100], first[40];
    int i, len = 0, r;
    InterlockedIncrement(&g_ui_inflight);
    val[0] = 0;
    first[0] = 0;
    countdown_watch_invoke(name, args, n);
    for (i = 0; i < n && i < 6 && args && !IsBadReadPtr(args, (UINT)(16 * (i + 1))); i++) {
        ui_format((const char *)args + 16 * i, one, sizeof one);
        if (!i) snprintf(first, sizeof first, "%s", one);
        len += snprintf(val + len, sizeof val - (size_t)len, "%s%s", i ? " | " : "", one);
    }
    if (name && !IsBadReadPtr(name, 1) && !strcmp(name, "_root.SetCountdown"))
        countdown_log((DWORD)(UINT_PTR)self, val);
    r = g_ui_inv_orig(self, edx, name, ret, args, n);
    if (name && !IsBadReadPtr(name, 1)) {
        if (strstr(name, "Get") && ret) {
            ui_format(ret, one, sizeof one);
            snprintf(val + len, sizeof val - (size_t)len, " => %s", one);
        }
        if (ui_indexed(name))
            snprintf(key, sizeof key, "()%s[%s]", name, first);
        else
            snprintf(key, sizeof key, "()%s", name);
        ui_note((DWORD)(UINT_PTR)self, key, val);
    }
    InterlockedDecrement(&g_ui_inflight);
    return r;
}

/* The latest entry for an exact key (any movie), or NULL. */
static const UiEntry *ui_latest(const char *key) {
    const UiEntry *best = NULL;
    int i;
    for (i = 0; i < g_ui_n; i++)
        if (!strcmp(g_ui[i].key, key) && (!best || g_ui[i].frame >= best->frame)) best = &g_ui[i];
    return best;
}

/* What a lab driver wants without reading overlay.ui: appended to
   overlay.state. Values are the game's own text keys (TEXT_...) or the
   literal text it was given. Anything shown can be stale if its movie is
   gone: ui_frame says when the newest write happened. */
static int ui_summary(char *out, size_t cap) {
    static const char *const legend[] = {"A", "B", "X", "Y", "START"};
    int n = 0, i, msel, mcnt = 0;
    const UiEntry *e;
    char key[120];
    if (!g_ui_n) return 0;
    msel = menu_read(&mcnt);
    EnterCriticalSection(&g_ui_cs);
    e = ui_latest("()main.SetTitleText");
    n += snprintf(out + n, cap - (size_t)n, "title=%s\n", e ? e->val : "");
    n += snprintf(out + n, cap - (size_t)n, "legend=");
    for (i = 0; i < 5; i++) {
        snprintf(key, sizeof key, "main.bar_mc.button%s_mc.text_txt.text", legend[i]);
        e = ui_latest(key);
        n += snprintf(out + n, cap - (size_t)n, "%s%s:%s", i ? " | " : "", legend[i], e ? e->val : "");
    }
    n += snprintf(out + n, cap - (size_t)n, "\n");
    e = ui_latest("main.bar_mc.message_mc.message_txt.text");
    n += snprintf(out + n, cap - (size_t)n, "message=%s\n", e ? e->val : "");
    e = ui_latest("main.bar_mc.help_mc.helpText1_txt.text");
    n += snprintf(out + n, cap - (size_t)n, "help=%s\n", e ? e->val : "");
    if (msel >= 0)
        n += snprintf(out + n, cap - (size_t)n, "menu_selected=%d\nmenu_items=%d\n", msel, mcnt);
    else
        n += snprintf(out + n, cap - (size_t)n, "menu_selected=\nmenu_items=\n");
    e = ui_latest("()_root.SetCountdown");
    n += snprintf(out + n, cap - (size_t)n, "countdown=%s\n", e ? e->val : "");
    e = ui_latest("()_root.SetEventDetails");
    n += snprintf(out + n, cap - (size_t)n, "event=%s\n", e ? e->val : "");
    {
        DWORD newest = 0;
        for (i = 0; i < g_ui_n; i++) {
            if (g_ui[i].frame > newest) newest = g_ui[i].frame;
            if (!strncmp(g_ui[i].key, "()_root.SetupPlayer[", 20) && n + 200 < (int)cap)
                n += snprintf(out + n, cap - (size_t)n, "player[%s=%s\n", g_ui[i].key + 20, g_ui[i].val);
        }
        n += snprintf(out + n, cap - (size_t)n, "ui_frame=%lu\n", (unsigned long)newest);
    }
    LeaveCriticalSection(&g_ui_cs);
    return n;
}

static void ui_install(void) {
    static int done;
    DWORD *vt = (DWORD *)(UINT_PTR)0x00C41CF4u, old;
    if (done) return;
    if (IsBadReadPtr(vt, 0x60) || vt[0x2C / 4] != 0x00991010u || vt[0x48 / 4] != 0x0098D2E0u) return;
    done = 1;
    InitializeCriticalSection(&g_ui_cs);
    g_ui_cs_ready = 1;
    g_ui_set_orig = (ui_set_fn)(UINT_PTR)vt[0x2C / 4];
    g_ui_inv_orig = (ui_inv_fn)(UINT_PTR)vt[0x48 / 4];
    if (!VirtualProtect(vt, 0x60, PAGE_READWRITE, &old)) {
        say("ui capture: cannot unprotect the movie vtable");
        return;
    }
    vt[0x2C / 4] = (DWORD)(UINT_PTR)ui_set_hook;
    vt[0x48 / 4] = (DWORD)(UINT_PTR)ui_inv_hook;
    VirtualProtect(vt, 0x60, old, &old);
    g_ui_installed = 1;
    say("ui capture: movie setter and invoke wrapped");
}

/* Restore the movie vtable on unload: a live dev replacement unloads this
   copy while the game keeps calling the vtable, so leaving our hooks in
   it made the next UI write jump into the unloaded module. */
void ui_hooks_uninstall(void) {
    DWORD *vt = (DWORD *)(UINT_PTR)0x00C41CF4u, old;
    if (!g_ui_installed) return;
    g_ui_installed = 0;
    if (!IsBadReadPtr(vt, 0x60) && VirtualProtect(vt, 0x60, PAGE_READWRITE, &old)) {
        vt[0x2C / 4] = (DWORD)(UINT_PTR)g_ui_set_orig;
        vt[0x48 / 4] = (DWORD)(UINT_PTR)g_ui_inv_orig;
        VirtualProtect(vt, 0x60, old, &old);
    }
    for (int i = 0; i < 200 && g_ui_inflight; i++) Sleep(5);
}

/* Writes overlay.ui when something changed: "<movie#> <path> = <value>
   @<frame> x<count>", in first-seen order. "()name" lines are Invoke calls
   with their arguments. */
static void ui_write(void) {
    static char text[UI_MAX * 300];
    char tmp[MAX_PATH + 16], path[MAX_PATH];
    size_t n = 0;
    int i;
    FILE *f;
    if (!g_ui_n || !g_ui_dirty) return;
    EnterCriticalSection(&g_ui_cs);
    g_ui_dirty = 0;
    for (i = 0; i < g_ui_n && n + 320 < sizeof text; i++)
        n += (size_t)snprintf(text + n, sizeof text - n, "m%d %s = %s @%lu x%lu\n", ui_movie_index(g_ui[i].movie),
                              g_ui[i].key, g_ui[i].val, (unsigned long)g_ui[i].frame, (unsigned long)g_ui[i].count);
    LeaveCriticalSection(&g_ui_cs);
    snprintf(path, sizeof path, "%s\\overlay.ui", g_dir);
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    f = fopen(tmp, "wb");
    if (!f) return;
    fwrite(text, 1, n, f);
    fclose(f);
    MoveFileExA(tmp, path, MOVEFILE_REPLACE_EXISTING);
}

static void nav_layers_text(char *out, size_t cap);
static int nav_append_state(char *out, size_t cap);

static void state_write(void) {
    ui_install();
    ui_write();
    char path[MAX_PATH], tmp[MAX_PATH], keys[32], layers[80], text[4096];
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
    nav_layers_text(layers, sizeof layers);
    GetLocalTime(&t);
    n = snprintf(text, sizeof text,
                 "time=%02d:%02d:%02d.%03d\nframe=%d\nfocus=%d\nphase=%s\nscreen=%s\nstack=%s\nlayers=%s\nrace=%s\nkeys=%s\n",
                 t.wHour, t.wMinute, t.wSecond, t.wMilliseconds, g_key_frame, game_has_focus(), state_phase(),
                 g_state_top, g_state_stack, layers, race_active_now() ? "running" : "stopped", keys);
    if (n <= 0 || n >= (int)sizeof text) return;
    n += ui_summary(text + n, sizeof text - (size_t)n);
    if (n < 0 || n >= (int)sizeof text - 128) return;
    n += nav_append_state(text + n, sizeof text - (size_t)n);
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
    if (!_stricmp(s, "End") || !_stricmp(s, "Start")) return VK_END;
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

/* ---- Menu navigation (dev build) --------------------------------------- */

/* `goto <target> [timeout_ms]` in overlay.keys resolves the shortest route
   over the small graph of front-end screens below and drives it in-process:
   menu items are reached with closed-loop Left/Right taps (the highlighted
   index is read every frame) and each step waits for the destination screen
   from the layer manager, so no round trip to the lab driver or fixed sleeps
   are needed.  overlay.state gains layers=, at=, nav=, nav_target=,
   nav_route=, nav_step= and nav_message=; overlay.log logs each step. */

#define NAV_MAX_STEPS 16
#define NAV_MAX_NODES 40
#define NAV_HOLD_MS 300
#define NAV_GAP_MS 350
#define NAV_SEL_MS 2500
#define NAV_READY_MS 8000
#define NAV_TIMEOUT_DEFAULT 90000

enum { NAV_KIND_KEY, NAV_KIND_ITEM };
typedef struct {
    const char *from, *to;
    int kind;
    DWORD arg;      /* virtual key or 0-based menu item index */
    DWORD wait_ms;  /* screen-transition timeout for this step */
} NavEdge;

static const NavEdge g_nav_edges[] = {
    /* title */
    {"title", "main", NAV_KIND_KEY, VK_RETURN, 30000},
    /* main menu items (0 season, 1 quick play, 2 online, 4 profile,
       6 options, 7 controls, 8 more) */
    {"main", "episode", NAV_KIND_ITEM, 0, 20000},
    {"main", "mode", NAV_KIND_ITEM, 1, 20000},
    {"main", "online", NAV_KIND_ITEM, 2, 25000},
    {"main", "profile", NAV_KIND_ITEM, 4, 15000},
    {"main", "options", NAV_KIND_ITEM, 6, 15000},
    {"main", "controls", NAV_KIND_ITEM, 7, 15000},
    {"main", "more", NAV_KIND_ITEM, 8, 15000},
    {"episode", "main", NAV_KIND_KEY, VK_ESCAPE, 10000},
    {"profile", "main", NAV_KIND_KEY, VK_ESCAPE, 10000},
    {"options", "main", NAV_KIND_KEY, VK_ESCAPE, 10000},
    {"controls", "main", NAV_KIND_KEY, VK_ESCAPE, 10000},
    {"more", "main", NAV_KIND_KEY, VK_ESCAPE, 10000},
    /* online menu (0 public, 1 private, 2 invitations) */
    {"online", "main", NAV_KIND_KEY, VK_ESCAPE, 10000},
    {"online", "mode-public", NAV_KIND_ITEM, 0, 15000},
    {"online", "mode-private", NAV_KIND_ITEM, 1, 15000},
    {"online", "invites", NAV_KIND_ITEM, 2, 15000},
    {"invites", "online", NAV_KIND_KEY, VK_ESCAPE, 10000},
    /* game-mode screen (layer 10, state +0x240 == 0) and its lobby */
    {"mode-public", "lobby-public-race", NAV_KIND_ITEM, 0, 20000},
    {"mode-public", "lobby-public-survival", NAV_KIND_ITEM, 1, 20000},
    {"mode-public", "lobby-public-elimination", NAV_KIND_ITEM, 2, 20000},
    {"mode-private", "lobby-private-race", NAV_KIND_ITEM, 0, 20000},
    {"mode-private", "lobby-private-survival", NAV_KIND_ITEM, 1, 20000},
    {"mode-private", "lobby-private-elimination", NAV_KIND_ITEM, 2, 20000},
    {"mode", "track", NAV_KIND_ITEM, 0, 15000},
    {"track", "race", NAV_KIND_ITEM, 0, 90000},
    {"lobby-public-race", "race", NAV_KIND_KEY, VK_END, 90000},
    {"lobby-public-survival", "race", NAV_KIND_KEY, VK_END, 90000},
    {"lobby-public-elimination", "race", NAV_KIND_KEY, VK_END, 90000},
    {"lobby-private-race", "race", NAV_KIND_KEY, VK_END, 90000},
    {"lobby-private-survival", "race", NAV_KIND_KEY, VK_END, 90000},
    {"lobby-private-elimination", "race", NAV_KIND_KEY, VK_END, 90000},
    {"lobby-public", "race", NAV_KIND_KEY, VK_END, 90000},
    {"lobby-private", "race", NAV_KIND_KEY, VK_END, 90000},
    {"race", "paused", NAV_KIND_KEY, VK_ESCAPE, 20000},
    {"paused", "race", NAV_KIND_KEY, VK_ESCAPE, 15000},
};

static int nav_layers_read(DWORD *ids, int max) {
    DWORD fm = word(0x00D64E04u), n, arr;
    int i;
    if (fm < 0x10000u) return 0;
    n = word(fm + 0x24);
    arr = word(fm + 0x28);
    if (!arr || n > (DWORD)max) n = (DWORD)max;
    if (n > 16) n = 16;
    for (i = 0; i < (int)n; i++) ids[i] = word(arr + 4u * (DWORD)i);
    return (int)n;
}

static void nav_layers_text(char *out, size_t cap) {
    DWORD ids[16];
    int n = nav_layers_read(ids, 16), i, len = 0;
    if (!cap) return;
    out[0] = 0;
    for (i = 0; i < n && len < (int)cap - 12; i++)
        len += snprintf(out + len, cap - (size_t)len, "%s%lu", i ? "," : "", (unsigned long)ids[i]);
}

static DWORD nav_active_object(void) {
    DWORD fm = word(0x00D64E04u), scnt, stk, tbl, id;
    if (fm < 0x10000u) return 0;
    scnt = word(fm + 0x24);
    stk = word(fm + 0x28);
    tbl = word(fm + 0x04);
    if (scnt < 1 || scnt > 16 || stk < 0x10000u || tbl < 0x10000u) return 0;
    id = word(stk + 4 * (scnt - 1));
    if (id >= 0x40) return 0;
    return word(tbl + id * 0x98 + 0x94);
}

static int nav_has_ci(const char *hay, const char *needle) {
    size_t nl = strlen(needle), i;
    if (!nl) return 1;
    for (; *hay; hay++) {
        for (i = 0; i < nl; i++) {
            unsigned char a = (unsigned char)hay[i], b = (unsigned char)needle[i];
            if (!a) break;
            if (tolower(a) != tolower(b)) break;
        }
        if (i == nl) return 1;
    }
    return 0;
}

static void nav_title_copy(char *out, size_t cap) {
    const UiEntry *e = NULL;
    if (!cap) return;
    out[0] = 0;
    if (g_ui_cs_ready) EnterCriticalSection(&g_ui_cs);
    if (g_ui_n) e = ui_latest("()main.SetTitleText");
    if (e) {
        strncpy(out, e->val, cap - 1);
        out[cap - 1] = 0;
    }
    if (g_ui_cs_ready) LeaveCriticalSection(&g_ui_cs);
}

/* Canonical name of the screen the game is on now. */
static const char *nav_at_screen(void) {
    DWORD ids[16], obj = 0, top = 0;
    int n;
    char title[160];
    state_read_stack();
    n = nav_layers_read(ids, 16);
    if (n > 0) top = ids[n - 1];
    if (state_has("pause")) return "paused";
    if (race_active_now()) return "race";
    /* The online sign-in movie (onlineprofilecreation) sits on top of a
       createsave layer in the same FE movie stack; check it first so the
       credentials screen reads signin, not createsave.  A plain profile
       creation screen has createsave on top and no onlineprofile movie. */
    if (state_has("onlineprofile") || state_has("signin") || state_has("profilecreation")) return "signin";
    if (state_has("createsave")) return "createsave";
    if (state_has("fe_press_start")) return "title";
    if (!g_state_stack[0]) return "loading";
    nav_title_copy(title, sizeof title);
    obj = nav_active_object();
    switch (top) {
    case 7:
    case 8:
        return "title";
    case 9:
        return "main";
    case 10:
        if (obj && word(obj) == 0x00BAFD34u) {
            DWORD gs = word(0x00D6EE78u);
            if (word(obj + 0x240u) == 1u) return "track";
            if (gs == 6u) return "mode-public";
            if (gs == 7u) return "mode-private";
            return "mode";
        }
        if (nav_has_ci(title, "CHOOSE_TRACK")) return "track";
        return "mode";
    case 13:
        return "credits";
    case 15:
        return "leaderboards";
    case 16:
        return "decals";
    case 27:
        return "online";
    case 28:
        return "more";
    case 29:
        return "stats";
    case 30:
        return "options";
    case 36:
        return "profile";
    case 40:
        return "invites";
    case 41:
        return "friends";
    case 45:
        return "vehicle";
    case 46:
        if (nav_has_ci(title, "PUBLIC") || nav_has_ci(title, "PRIVATE")) {
            int pub = nav_has_ci(title, "PUBLIC");
            if (nav_has_ci(title, "RACE")) return pub ? "lobby-public-race" : "lobby-private-race";
            if (nav_has_ci(title, "SURVIVAL")) return pub ? "lobby-public-survival" : "lobby-private-survival";
            if (nav_has_ci(title, "ELIMINATION")) return pub ? "lobby-public-elimination" : "lobby-private-elimination";
            return pub ? "lobby-public" : "lobby-private";
        }
        return "lobby";
    case 47:
        return "popup";
    case 48:
        return "create";
    case 49:
        return "quickmatch";
    case 54:
        return "episode";
    case 55:
        return "event";
    case 56:
        return "controls";
    default:
        break;
    }
    if (nav_has_ci(title, "MAIN_MENU")) return "main";
    if (nav_has_ci(title, "ONLINE_PLAY")) return "online";
    if (nav_has_ci(title, "LOBBY")) return "lobby";
    return "unknown";
}

/* Friendly aliases accepted by goto. */
static const char *nav_canon(const char *t) {
    static const struct { const char *alias, *canon; } aliases[] = {
        {"menu", "main"}, {"main-menu", "main"}, {"mainmenu", "main"},
        {"online-menu", "online"}, {"online-play", "online"},
        {"public-mode", "mode-public"}, {"private-mode", "mode-private"},
        {"quick-play", "mode"}, {"quickplay", "mode"},
        {"public-lobby", "lobby-public"}, {"private-lobby", "lobby-private"},
        {"public-lobby-race", "lobby-public-race"}, {"public-lobby-survival", "lobby-public-survival"},
        {"public-lobby-elimination", "lobby-public-elimination"},
        {"private-lobby-race", "lobby-private-race"}, {"private-lobby-survival", "lobby-private-survival"},
        {"private-lobby-elimination", "lobby-private-elimination"},
        {"public-race", "lobby-public-race"}, {"public-survival", "lobby-public-survival"},
        {"public-elimination", "lobby-public-elimination"},
        {"private-race", "lobby-private-race"}, {"private-survival", "lobby-private-survival"},
        {"private-elimination", "lobby-private-elimination"},
        {"pause", "paused"}, {"pause-menu", "paused"},
        {"invitations", "invites"}, {"friends-list", "friends"},
        {"start", "title"}, {"press-start", "title"},
        {"season", "episode"},
    };
    size_t i;
    for (i = 0; i < sizeof aliases / sizeof aliases[0]; i++)
        if (!_stricmp(t, aliases[i].alias)) return aliases[i].canon;
    return t;
}

static const char *nav_key_name(DWORD vk) {
    switch (vk) {
    case VK_RETURN: return "Return";
    case VK_ESCAPE: return "Escape";
    case VK_RIGHT: return "Right";
    case VK_LEFT: return "Left";
    case VK_END: return "End";
    default: return "key";
    }
}

enum { NAV_ST_IDLE, NAV_ST_RUNNING, NAV_ST_REACHED, NAV_ST_FAILED };
static int g_nav_status = NAV_ST_IDLE;
static char g_nav_target[40], g_nav_route[400], g_nav_step[24], g_nav_message[160];
static const char *g_nav_start_at = "?";
static const NavEdge *g_nav_plan[NAV_MAX_STEPS];
static int g_nav_edge_n, g_nav_edge_i;
static DWORD g_nav_start_ms, g_nav_deadline;
static int g_nav_phase, g_nav_pending, g_nav_sel_prev, g_nav_sel_retry, g_nav_retries;
static WORD g_nav_vk;
static DWORD g_nav_hold_until, g_nav_wait_until, g_nav_next_tap, g_nav_key_ms;
static int g_nav_taps;

enum { NAV_PH_EDGE, NAV_PH_MENU, NAV_PH_HOLD, NAV_PH_WAIT_SEL, NAV_PH_WAIT_TRANS };

static void nav_fail(const char *msg) {
    g_nav_status = NAV_ST_FAILED;
    snprintf(g_nav_message, sizeof g_nav_message, "%s", msg);
    say("nav: failed: %s (target %s at step %s, at %s)", msg, g_nav_target, g_nav_step, nav_at_screen());
}

static int nav_append_state(char *out, size_t cap) {
    static const char *const names[] = {"idle", "running", "reached", "failed"};
    int st = (int)g_nav_status;
    if (st < 0 || st > 3) st = 0;
    return snprintf(out, cap,
                    "at=%s\nnav=%s\nnav_target=%s\nnav_route=%s\nnav_step=%s\nnav_message=%s\n",
                    nav_at_screen(), names[st], g_nav_target, g_nav_route, g_nav_step, g_nav_message);
}

/* A goto target names one node, or a family: lobby-public accepts every
   public lobby variant, lobby every lobby. */
static int nav_target_match(const char *node, const char *target) {
    if (!_stricmp(node, target)) return 1;
    if (!_stricmp(target, "lobby") && !_strnicmp(node, "lobby-", 6)) return 1;
    if (!_stricmp(target, "lobby-public") && !_strnicmp(node, "lobby-public", 12)) return 1;
    if (!_stricmp(target, "lobby-private") && !_strnicmp(node, "lobby-private", 13)) return 1;
    return 0;
}

static void nav_start(const char *target_arg, DWORD timeout_ms) {
    const char *nodes[NAV_MAX_NODES];
    int prev[NAV_MAX_NODES], pedge[NAV_MAX_NODES], queue[NAV_MAX_NODES];
    const char *target = nav_canon(target_arg);
    const char *at;
    int nn = 0, start = -1, goal = -1, qh = 0, qt = 0, i, e, n = 0, rev_edges[NAV_MAX_STEPS], rev_n = 0, known = 0;
    DWORD now = GetTickCount();
    state_read_stack();
    at = nav_at_screen();
    g_nav_start_at = at;
    g_nav_edge_i = g_nav_edge_n = 0;
    g_nav_taps = 0;
    g_nav_plan[0] = NULL;
    g_nav_target[0] = g_nav_route[0] = g_nav_step[0] = g_nav_message[0] = 0;
    g_nav_status = NAV_ST_RUNNING;
    g_nav_start_ms = now;
    if (!timeout_ms) timeout_ms = NAV_TIMEOUT_DEFAULT;
    g_nav_deadline = now + timeout_ms;
    snprintf(g_nav_target, sizeof g_nav_target, "%s", target);
    if (nav_target_match(at, target)) {
        g_nav_status = NAV_ST_REACHED;
        snprintf(g_nav_route, sizeof g_nav_route, "%s", at);
        snprintf(g_nav_step, sizeof g_nav_step, "0/0");
        snprintf(g_nav_message, sizeof g_nav_message, "already there");
        say("nav: goto %s: already at %s", target, at);
        return;
    }
    for (i = 0; i < (int)(sizeof g_nav_edges / sizeof g_nav_edges[0]); i++) {
        const char *ends[2];
        int k;
        ends[0] = g_nav_edges[i].from;
        ends[1] = g_nav_edges[i].to;
        for (k = 0; k < 2; k++) {
            int found = 0;
            for (e = 0; e < nn; e++)
                if (!_stricmp(nodes[e], ends[k])) found = 1;
            if (!found && nn < NAV_MAX_NODES) nodes[nn++] = ends[k];
        }
    }
    for (e = 0; e < nn; e++) {
        if (!_stricmp(nodes[e], at)) start = e;
        if (nav_target_match(nodes[e], target)) known = 1;
    }
    if (!known) {
        g_nav_status = NAV_ST_FAILED;
        snprintf(g_nav_route, sizeof g_nav_route, "%s", at);
        snprintf(g_nav_message, sizeof g_nav_message, "unknown target");
        say("nav: unknown target \"%s\"", target_arg);
        return;
    }
    if (start < 0) {
        g_nav_status = NAV_ST_FAILED;
        snprintf(g_nav_route, sizeof g_nav_route, "%s", at);
        snprintf(g_nav_message, sizeof g_nav_message, "no route from %s (not a menu screen)", at);
        say("nav: no route from %s to %s", at, target);
        return;
    }
    for (i = 0; i < nn; i++) prev[i] = -1;
    prev[start] = -2;
    queue[qt++] = start;
    while (qh < qt) {
        int u = queue[qh++];
        if (nav_target_match(nodes[u], target)) {
            goal = u;
            break;
        }
        for (i = 0; i < (int)(sizeof g_nav_edges / sizeof g_nav_edges[0]); i++) {
            int v;
            if (_stricmp(g_nav_edges[i].from, nodes[u])) continue;
            for (v = 0; v < nn; v++)
                if (!_stricmp(nodes[v], g_nav_edges[i].to)) break;
            if (v < nn && prev[v] == -1) {
                prev[v] = u;
                pedge[v] = i;
                queue[qt++] = v;
            }
        }
    }
    if (goal < 0) {
        g_nav_status = NAV_ST_FAILED;
        snprintf(g_nav_route, sizeof g_nav_route, "%s", at);
        snprintf(g_nav_message, sizeof g_nav_message, "no route");
        say("nav: no route from %s to %s", at, target);
        return;
    }
    for (i = goal; prev[i] >= 0; i = prev[i])
        if (rev_n < NAV_MAX_STEPS) rev_edges[rev_n++] = pedge[i];
    if (rev_n > NAV_MAX_STEPS) rev_n = NAV_MAX_STEPS;
    for (i = 0; i < rev_n; i++) g_nav_plan[i] = &g_nav_edges[rev_edges[rev_n - 1 - i]];
    g_nav_edge_n = rev_n;
    /* route string: at > each edge destination */
    n = snprintf(g_nav_route, sizeof g_nav_route, "%s", at);
    for (i = 0; i < g_nav_edge_n && n < (int)sizeof g_nav_route - 8; i++)
        n += snprintf(g_nav_route + n, sizeof g_nav_route - (size_t)n, ">%s", g_nav_plan[i]->to);
    snprintf(g_nav_step, sizeof g_nav_step, "0/%d", g_nav_edge_n);
    g_nav_phase = NAV_PH_EDGE;
    say("nav: goto %s from %s route: %s", target, at, g_nav_route);
}

static void nav_drive(void) {
    DWORD now = GetTickCount();
    if (g_nav_status != NAV_ST_RUNNING) return;
    if ((LONG)(now - g_nav_deadline) >= 0) {
        char msg[120];
        snprintf(msg, sizeof msg, "timeout at step %s (at %s)", g_nav_step, nav_at_screen());
        nav_fail(msg);
        return;
    }
    if (g_nav_phase == NAV_PH_EDGE) {
        const NavEdge *e = g_nav_plan[g_nav_edge_i];
        snprintf(g_nav_step, sizeof g_nav_step, "%d/%d", g_nav_edge_i + 1, g_nav_edge_n);
        g_nav_retries = 0;
        if (e->kind == NAV_KIND_KEY) {
            if (!game_has_focus()) return;
            say("nav: step %d/%d %s -> %s: tap %s", g_nav_edge_i + 1, g_nav_edge_n, e->from, e->to, nav_key_name(e->arg));
            g_nav_vk = (WORD)e->arg;
            g_nav_pending = 0;
            g_nav_taps++;
            keys_send(g_nav_vk, 0);
            g_nav_key_ms = now;
            g_nav_hold_until = now + NAV_HOLD_MS;
            g_nav_next_tap = now + NAV_HOLD_MS + NAV_GAP_MS;
            g_nav_phase = NAV_PH_HOLD;
            return;
        }
        g_nav_sel_retry = 0;
        g_nav_wait_until = now + NAV_READY_MS;
        g_nav_phase = NAV_PH_MENU;
        return;
    }
    if (g_nav_phase == NAV_PH_MENU) {
        const NavEdge *e = g_nav_plan[g_nav_edge_i];
        int cnt = 0, sel;
        if (!game_has_focus()) return;
        sel = menu_read(&cnt);
        if (sel < 0 || cnt <= (int)e->arg) {
            if ((LONG)(now - g_nav_wait_until) >= 0) {
                char msg[120];
                snprintf(msg, sizeof msg, "menu not ready at %s (sel %d, count %d)", e->from, sel, cnt);
                nav_fail(msg);
            }
            return;
        }
        if ((LONG)(now - g_nav_next_tap) < 0) return;
        if (sel == (int)e->arg) {
            say("nav: step %d/%d %s -> %s: select item %d/%d, tap Return", g_nav_edge_i + 1, g_nav_edge_n,
                e->from, e->to, sel, cnt);
            g_nav_vk = VK_RETURN;
            g_nav_pending = 0;
            g_nav_taps++;
            keys_send(g_nav_vk, 0);
            g_nav_key_ms = now;
            g_nav_hold_until = now + NAV_HOLD_MS;
            g_nav_next_tap = now + NAV_HOLD_MS + NAV_GAP_MS;
            g_nav_phase = NAV_PH_HOLD;
            return;
        }
        g_nav_pending = 1;
        g_nav_sel_prev = sel;
        g_nav_vk = sel < (int)e->arg ? VK_RIGHT : VK_LEFT;
        say("nav: step %d/%d %s -> %s: %s (selection %d, want %d of %d)", g_nav_edge_i + 1, g_nav_edge_n,
            e->from, e->to, nav_key_name(g_nav_vk), sel, e->arg, cnt);
        g_nav_taps++;
        keys_send(g_nav_vk, 0);
        g_nav_key_ms = now;
        g_nav_hold_until = now + NAV_HOLD_MS;
        g_nav_next_tap = now + NAV_HOLD_MS + NAV_GAP_MS;
        g_nav_phase = NAV_PH_HOLD;
        return;
    }
    if (g_nav_phase == NAV_PH_HOLD) {
        if ((LONG)(now - g_nav_hold_until) < 0) return;
        keys_send(g_nav_vk, 1);
        if (g_nav_pending == 1) {
            g_nav_phase = NAV_PH_WAIT_SEL;
            g_nav_wait_until = now + NAV_SEL_MS;
        } else {
            const NavEdge *e = g_nav_plan[g_nav_edge_i];
            g_nav_phase = NAV_PH_WAIT_TRANS;
            g_nav_wait_until = now + e->wait_ms;
            g_nav_pending = 0;
        }
        return;
    }
    if (g_nav_phase == NAV_PH_WAIT_SEL) {
        int cnt = 0, sel = menu_read(&cnt);
        if (sel >= 0 && sel != g_nav_sel_prev) {
            g_nav_sel_retry = 0;
            g_nav_pending = 0;
            g_nav_wait_until = now + NAV_READY_MS;
            g_nav_phase = NAV_PH_MENU;
            return;
        }
        if ((LONG)(now - g_nav_wait_until) >= 0) {
            if (g_nav_sel_retry < 5 && game_has_focus()) {
                g_nav_sel_retry++;
                say("nav: selection did not move from %d; retapping %s", g_nav_sel_prev, nav_key_name(g_nav_vk));
                g_nav_taps++;
                keys_send(g_nav_vk, 0);
                g_nav_key_ms = now;
                g_nav_hold_until = now + NAV_HOLD_MS;
                g_nav_next_tap = now + NAV_HOLD_MS + NAV_GAP_MS;
                g_nav_phase = NAV_PH_HOLD;
            } else {
                char msg[120];
                snprintf(msg, sizeof msg, "selection stuck at %d (at %s)", g_nav_sel_prev, nav_at_screen());
                nav_fail(msg);
            }
        }
        return;
    }
    if (g_nav_phase == NAV_PH_WAIT_TRANS) {
        const NavEdge *e = g_nav_plan[g_nav_edge_i];
        const char *at = nav_at_screen();
        if (!strcmp(at, e->to)) {
            g_nav_edge_i++;
            if (g_nav_edge_i >= g_nav_edge_n) {
                g_nav_status = NAV_ST_REACHED;
                snprintf(g_nav_step, sizeof g_nav_step, "%d/%d", g_nav_edge_n, g_nav_edge_n);
                snprintf(g_nav_message, sizeof g_nav_message, "reached");
                say("nav: reached %s from %s in %lu ms, %d taps, route %s", g_nav_target, g_nav_start_at,
                    (unsigned long)(now - g_nav_start_ms), g_nav_taps, g_nav_route);
            } else {
                say("nav: step %d/%d reached %s after %lu ms", g_nav_edge_i, g_nav_edge_n, e->to,
                    (unsigned long)(now - g_nav_start_ms));
                g_nav_phase = NAV_PH_EDGE;
            }
            return;
        }
        /* A confirm can be swallowed while the just-opened menu is still
           loading (the same way a selection key can).  Retry the Return on
           an item edge while the game still reports the source screen. */
        if (e->kind == NAV_KIND_ITEM && !strcmp(at, e->from) && g_nav_retries < 5 &&
            (DWORD)(now - g_nav_key_ms) >= 2500u && game_has_focus()) {
            g_nav_retries++;
            say("nav: still at %s after Return; retapping Return", at);
            g_nav_vk = VK_RETURN;
            g_nav_pending = 0;
            g_nav_taps++;
            keys_send(g_nav_vk, 0);
            g_nav_key_ms = now;
            g_nav_hold_until = now + NAV_HOLD_MS;
            g_nav_next_tap = now + NAV_HOLD_MS + NAV_GAP_MS;
            g_nav_phase = NAV_PH_HOLD;
            return;
        }
        if ((LONG)(now - g_nav_wait_until) >= 0) {
            char msg[120];
            snprintf(msg, sizeof msg, "timeout waiting for %s (at %s)", e->to, at);
            nav_fail(msg);
        }
        return;
    }
}

static KeyCmd *keys_add(int kind) {
    KeyCmd *c;
    if (g_key_count >= KEYS_MAX) return NULL;
    c = &g_keys[g_key_count++];
    memset(c, 0, sizeof *c);
    c->kind = kind;
    return c;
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
    while (buf[i] && g_key_count < KEYS_MAX - 8) {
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
            KeyCmd *c = keys_add(KEY_WAIT);
            if (c) c->ms = (DWORD)atoi(line + a + 5);
        } else if (!strncmp(line + a, "waitfor ", 8)) {
            /* waitfor <timeout_ms> <screen text>: hold the script until a
               movie name on the stack contains the text; if the timeout
               passes first the script stops (no blind keys after it). */
            char *end;
            KeyCmd *c = keys_add(KEY_WAITFOR);
            if (c) {
                c->ms = (DWORD)strtoul(line + a + 8, &end, 10);
                while (*end == ' ' || *end == '	') end++;
                strncpy(c->text, end, sizeof c->text - 1);
            }
        } else if (!strncmp(line + a, "dump ", 5)) {
            KeyCmd *c = keys_add(KEY_DUMP);
            if (c) strncpy(c->text, line + a + 5, sizeof c->text - 1);
        } else if (!strncmp(line + a, "scan ", 5)) {
            KeyCmd *c = keys_add(KEY_SCAN);
            if (c) strncpy(c->text, line + a + 5, sizeof c->text - 1);
        } else if (!strncmp(line + a, "refscan ", 8)) {
            KeyCmd *c = keys_add(KEY_REFSCAN);
            if (c) strncpy(c->text, line + a + 8, sizeof c->text - 1);
        } else if (!strncmp(line + a, "table ", 6)) {
            KeyCmd *c = keys_add(KEY_TABLE);
            if (c) strncpy(c->text, line + a + 6, sizeof c->text - 1);
        } else if (!strncmp(line + a, "movie ", 6)) {
            KeyCmd *c = keys_add(KEY_MOVIE);
            if (c) strncpy(c->text, line + a + 6, sizeof c->text - 1);
        } else if (!strncmp(line + a, "goto ", 5) || !strncmp(line + a, "nav ", 4)) {
            const char *p = line + a + (line[a] == 'g' ? 5 : 4);
            char target[40];
            int ti = 0;
            while (*p == ' ' || *p == '\t') p++;
            while (*p && *p != ' ' && *p != '\t' && ti < (int)sizeof target - 1) target[ti++] = *p++;
            target[ti] = 0;
            while (*p == ' ' || *p == '\t') p++;
            if (!ti) {
                say("keys: ignored line: %.40s", line + a);
                continue;
            }
            {
                KeyCmd *c = keys_add(KEY_GOTO);
                if (c) {
                    strncpy(c->text, target, sizeof c->text - 1);
                    c->ms = *p ? (DWORD)strtoul(p, NULL, 10) : 0;
                }
            }
        } else if (!strncmp(line + a, "tap ", 4)) {
            const char *p = line + a + 4;
            while (*p == ' ' || *p == '\t') p++;
            KeyCmd *c = keys_add(KEY_TAP);
            if (c) c->vk = keys_vk(p);
        } else if (!strncmp(line + a, "type ", 5)) {
            const char *p = line + a + 5;
            while (*p == ' ' || *p == '\t') p++;
            KeyCmd *c = keys_add(KEY_TYPE);
            if (c) strncpy(c->text, p, sizeof c->text - 1);
        } else if (!strncmp(line + a, "signin ", 7) || !strncmp(line + a, "login ", 6)) {
            /* Online sign-in action from the default state (fresh open:
               cursor at the end of the username):
                 Tab           focus password
                 Backspace x16 clear password
                 type <pass>   password
                 Tab           select the entire username
                 type <user>   replace it (or "-" clears it with Backspace)
                 Return        save and close
               Works only on the online login screen (onlineprofilecreation). */
            const char *p = line + a + (line[a] == 's' ? 7 : 6);
            char user[40] = "", pass[40] = "";
            int ui = 0, pi = 0;
            KeyCmd *c;
            while (*p == ' ' || *p == '\t') p++;
            while (*p && *p != ' ' && *p != '\t' && ui < (int)sizeof user - 1) user[ui++] = *p++;
            user[ui] = 0;
            while (*p == ' ' || *p == '\t') p++;
            while (*p && *p != ' ' && *p != '\t' && pi < (int)sizeof pass - 1) pass[pi++] = *p++;
            pass[pi] = 0;
            if (!ui) {
                say("keys: ignored line: %.40s", line + a);
                continue;
            }
            c = keys_add(KEY_TAP);
            if (c) c->vk = VK_TAB;
            c = keys_add(KEY_BACKSPACES);
            if (c) c->ms = 16;
            if (pi) {
                c = keys_add(KEY_TYPE);
                if (c) strncpy(c->text, pass, sizeof c->text - 1);
            }
            c = keys_add(KEY_TAP);
            if (c) c->vk = VK_TAB;
            if (!strcmp(user, "-")) {
                c = keys_add(KEY_BACKSPACES);
                if (c) c->ms = 1;
            } else {
                c = keys_add(KEY_TYPE);
                if (c) strncpy(c->text, user, sizeof c->text - 1);
            }
            c = keys_add(KEY_TAP);
            if (c) c->vk = VK_RETURN;
            say("keys: signin user=%s password=%d chars", user, pi);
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
#ifdef OVERLAY_DEV
    if (InterlockedExchange(&g_state_now, 0) || g_key_frame % 15 == 0) state_write();
#else
    if (g_key_frame % 15 == 0) state_write();
#endif
    if (g_key_frame % 15 == 7) state_dump();
    if (g_key_state == 0) {
        if (g_key_frame % 10 == 0) keys_load();
        return;
    }
    if (g_nav_status == NAV_ST_RUNNING) {
        nav_drive();
        if (g_nav_status == NAV_ST_RUNNING) return;
        if (g_nav_status == NAV_ST_FAILED) {
            say("keys: goto failed; script stopped");
            g_key_state = 0;
            return;
        }
        g_key_index++;
        g_key_until = now + 200;
        if (g_key_index >= g_key_count) {
            g_key_state = 0;
            say("keys: script done");
        }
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
        if (c->kind == KEY_MOVIE) {
            state_movie(c->text);
            g_key_index++;
            return;
        }
        if (c->kind == KEY_TABLE) {
            state_table(c->text);
            g_key_index++;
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
        if (c->kind == KEY_GOTO) {
            nav_start(c->text, c->ms);
            say("keys: goto %s", c->text);
            if (g_nav_status == NAV_ST_RUNNING) return;
            if (g_nav_status == NAV_ST_REACHED) {
                g_key_index++;
                g_key_until = now + 200;
                if (g_key_index >= g_key_count) {
                    g_key_state = 0;
                    say("keys: script done");
                }
                return;
            }
            say("keys: goto failed; script stopped");
            g_key_state = 0;
            return;
        }
        if (c->kind == KEY_BACKSPACES) {
            DWORD n;
            for (n = 0; n < c->ms; n++) {
                keys_send(VK_BACK, 0);
                keys_send(VK_BACK, 1);
            }
            say("keys: backspace x%lu", (unsigned long)c->ms);
            g_key_index++;
            g_key_until = now + 300;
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
#else
/* Release builds: only the countdown watcher, none of the dev UI capture. */
typedef int(__fastcall *count_set_fn)(void *, void *, const char *, const void *, int);
typedef int(__fastcall *count_inv_fn)(void *, void *, const char *, void *, const void *, int);
static count_set_fn g_count_set_orig;
static count_inv_fn g_count_inv_orig;
static int g_count_installed;
static volatile LONG g_ui_inflight;
static int __fastcall count_set_hook(void *self, void *edx, const char *path, const void *value, int type) {
    int r;
    InterlockedIncrement(&g_ui_inflight);
    countdown_watch_set(path, value);
    r = g_count_set_orig(self, edx, path, value, type);
    InterlockedDecrement(&g_ui_inflight);
    return r;
}
static int __fastcall count_inv_hook(void *self, void *edx, const char *name, void *ret, const void *args, int n) {
    int r;
    InterlockedIncrement(&g_ui_inflight);
    countdown_watch_invoke(name, args, n);
    r = g_count_inv_orig(self, edx, name, ret, args, n);
    InterlockedDecrement(&g_ui_inflight);
    return r;
}
void countdown_watch_install(void) {
    static int done, warned;
    DWORD *vt = (DWORD *)(UINT_PTR)0x00C41CF4u, old;
    if (done) return;
    if (IsBadReadPtr(vt, 0x60) || vt[0x2C / 4] != 0x00991010u || vt[0x48 / 4] != 0x0098D2E0u) {
        if (!warned) {
            warned = 1;
            say("countdown watch: movie vtable does not match");
        }
        return;
    }
    done = 1;
    g_count_set_orig = (count_set_fn)(UINT_PTR)vt[0x2C / 4];
    g_count_inv_orig = (count_inv_fn)(UINT_PTR)vt[0x48 / 4];
    if (!VirtualProtect(vt, 0x60, PAGE_READWRITE, &old)) {
        say("countdown watch: cannot unprotect the movie vtable");
        return;
    }
    vt[0x2C / 4] = (DWORD)(UINT_PTR)count_set_hook;
    vt[0x48 / 4] = (DWORD)(UINT_PTR)count_inv_hook;
    VirtualProtect(vt, 0x60, old, &old);
    g_count_installed = 1;
    say("countdown watch: movie setter and invoke wrapped");
}
void ui_hooks_uninstall(void) {
    DWORD *vt = (DWORD *)(UINT_PTR)0x00C41CF4u, old;
    if (!g_count_installed) return;
    g_count_installed = 0;
    if (!IsBadReadPtr(vt, 0x60) && VirtualProtect(vt, 0x60, PAGE_READWRITE, &old)) {
        vt[0x2C / 4] = (DWORD)(UINT_PTR)g_count_set_orig;
        vt[0x48 / 4] = (DWORD)(UINT_PTR)g_count_inv_orig;
        VirtualProtect(vt, 0x60, old, &old);
    }
    for (int i = 0; i < 200 && g_ui_inflight; i++) Sleep(5);
}
#endif
