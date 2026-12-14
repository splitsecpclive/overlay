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
