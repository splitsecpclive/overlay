/*
 * overlay.dll: draws a 3D track map and a speedometer inside Split/Second.
 *
 * Players put it next to SplitSecond.exe as dinput8.dll: the game loads it
 * at start, and it passes the DirectInput calls on to the system's own
 * dinput8.dll (dinput8.def, the end of this file). For development it can
 * also be injected into a running game (inject_pid.exe, built here):
 *
 *   inject_pid.exe <pid> overlay.dll        (eject.exe <pid> to unload)
 *
 * It hooks IDirect3DDevice9::Present and draws over each finished frame.
 * Everything it shows is read from the game's memory with the addresses in
 * docs/game-internals.md: the cars, their handling block and the camera.
 * Over the whole screen it draws the road edges, your trail, the cars and
 * their names in the game camera's own projection (its position, axes and
 * field of view), so they sit on the real road if the projection is exact.
 * The map panel is a top-down view centred on you, the camera's heading up.
 *
 * Text is drawn in the game's own HUD font, read from the game's memory
 * (game_font()); overlay-font.bin, if present, stands in until it is found.
 * Data files, next to the DLL (make_data.py writes them):
 *   overlay-font.bin   glyph atlas (optional, see above)
 *   overlay-track.bin  development only: the website's Downtown roads, drawn
 *                      instead of the game's own track graph
 * Log: overlay.log next to the DLL.
 *
 * Keys: F8 shows or hides the overlay, F10 turns the full-screen
 * projection off and on. The map zoom follows speed by itself.
 */
#define CINTERFACE
#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <windows.h>
#include <tlhelp32.h>
#include <d3d9.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <intrin.h>

#pragma comment(lib, "d3d9.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "ws2_32.lib")

#include "overlay_internal.h"

static void overlay(IDirect3DDevice9 *d);

/* ---- Logging ------------------------------------------------------------- */

static HMODULE g_module;
char g_dir[MAX_PATH];
static FILE *g_log;

void say(const char *fmt, ...) {
    if (!g_log) return;
    SYSTEMTIME t;
    GetLocalTime(&t);
    fprintf(g_log, "%02d:%02d:%02d.%03d ", t.wHour, t.wMinute, t.wSecond, t.wMilliseconds);
    va_list ap;
    va_start(ap, fmt);
    vfprintf(g_log, fmt, ap);
    va_end(ap);
    fputc('\n', g_log);
    fflush(g_log);
}

/* ---- Reading the game's memory ------------------------------------------ */

/* clang-cl's /EHa drops the SEH try level before a direct memcpy intrinsic
   call (the intrinsic is nounwind), which lets an access violation in it
   escape the __try below. Call through a volatile pointer so it stays an
   ordinary indirect call and the __try is active while the copy faults. */
typedef void *(__cdecl *OverlayMemcpyFn)(void *, const void *, size_t);
static OverlayMemcpyFn volatile g_memcpy = memcpy;

/* Read game memory without raising: ReadProcessMemory reports an unreadable
   page instead of faulting, so the memory scans below (and the background
   font thread at race start) cannot crash the game if the game unmaps or
   reshapes a region while they run. */
static SIZE_T read_mem(DWORD address, void *out, SIZE_T size) {
    SIZE_T got = 0;
    if (!ReadProcessMemory(GetCurrentProcess(), (const void *)(UINT_PTR)address, out, size, &got))
        return got;
    return got;
}

int peek(DWORD address, void *out, size_t size) {
    if (address < 0x10000) return 0;
    __try {
        g_memcpy(out, (const void *)(UINT_PTR)address, size);
        return 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

DWORD word(DWORD address) {
    DWORD value = 0;
    return peek(address, &value, 4) ? value : 0;
}

typedef struct {
    int slot, local, ai, handling, drifting;
    DWORD player; /* player record (0 for drone cars with none) */
    BYTE flags;   /* player record +0x6C, the control-mode byte */
    int wrecked; /* handling +0xF60 is 2 from a wreck to the respawn, 1 from a survival
                    bomb; your vehicle +0x67C also leaves 0x1D through the crash cinematic */
    int car_state, car_state2; /* +0xF60 and +0xF64, logged as they change */
    DWORD state, vehicle;
    float steer, brake, accel;
    float pos[3];
    float rot[3][4]; /* rows: left, up, nose */
    float vel[3];
    float mph, slip;
    char name[33]; /* player record +0x78 */
    int has_box;
    float box_min[3], box_max[3]; /* bounding box in the car's frame, handling +0xF2C/+0xF3C */
} Car;

static int finite3(const float *v) {
    return isfinite(v[0]) && isfinite(v[1]) && isfinite(v[2]);
}

static int read_car(Car *c, DWORD v, int slot, int local, int ai, DWORD player, BYTE flags, DWORD handling) {
    memset(c, 0, sizeof *c);
    c->slot = slot;
    c->local = local;
    c->ai = ai;
    c->player = player;
    c->flags = flags;
    c->vehicle = v;
    if (player) {
        if (!peek(player + 0x78, c->name, 32)) c->name[0] = 0;
        c->name[32] = 0;
        for (char *ch = c->name; *ch; ch++)
            if (*ch < 32 || *ch > 126) *ch = '?';
    }
    if (!peek(v + 0x500, &c->steer, 4) || !peek(v + 0x518, &c->brake, 4) ||
        !peek(v + 0x538, &c->accel, 4) || !peek(v + 0x67C, &c->state, 4) ||
        !peek(v + 0x175C, c->pos, 12) || !peek(v + 0x177C, c->rot, 48) ||
        !peek(v + 0x17BC, c->vel, 12) || !finite3(c->pos) || !finite3(c->vel))
        return 0;
    if (handling) {
        DWORD block = handling + HANDLING_STRIDE * slot;
        BYTE drifting;
        int car_state = 0;
        c->car_state = c->car_state2 = -1;
        if (peek(block + 0xF4C, &c->mph, 4) && peek(block + 0xF58, &c->slip, 4) &&
            peek(block + 0xF88, &drifting, 1)) {
            c->drifting = drifting != 0;
            /* The handling block's state says 2 while the car is wrecked, but
               it can flip back to 7 while the game still plays the crash
               cinematic; 0x1D is the vehicle state +0x67C only on track (and
               only then does the game send updates) and the other values seen
               through a wreck were 0x18, 0x17, 0x9 and 0x1.  Count both, so
               the HUD stays hidden for the whole wreck; for the other cars
               keep to the handling state (a remote car's state can change
               while it is not updated). */
            c->wrecked = (peek(block + 0xF60, &car_state, 4) && (car_state == 1 || car_state == 2)) ||
                         (c->local && c->state != 0x1D);
            c->car_state = car_state;
            if (!peek(block + 0xF64, &c->car_state2, 4)) c->car_state2 = -1;
            c->handling = 1;
        }
        c->has_box = peek(block + 0xF2C, c->box_min, 12) && peek(block + 0xF3C, c->box_max, 12) &&
                     finite3(c->box_min) && finite3(c->box_max) &&
                     c->box_max[0] > c->box_min[0] && c->box_max[2] - c->box_min[2] < 30.0f;
    }
    return 1;
}

static int read_cars(Car *cars, int max) {
    if (word(RUN_STATE) != RUN_STATE_VTABLE) return 0;
    DWORD race = word(RUN_STATE + 0x10);
    DWORD sub = race ? word(race + 0x14) : 0;
    if (!sub) return 0;
    DWORD updaters = word(sub + 0x130), groups = word(sub + 0x134);
    DWORD count = updaters ? word(updaters + 4) : 0;
    if (!groups || count > 16) return 0;
    DWORD handling = word(HANDLING_TABLE);
    int n = 0;
    for (DWORD i = 0; i < count && n < max; i++) {
        DWORD updater = word(updaters + 8 + 4 * i);
        if (!updater) continue;
        DWORD slot = word(updater + 0x14);
        DWORD net = word(updater + 0x20);
        DWORD player = net ? word(net + 0x18) : 0;
        DWORD table = word(groups + 0x20 + 0x20 * i);
        BYTE flags;
        if (!player || !table || slot > 15 || !peek(player + 0x6C, &flags, 1)) continue;
        DWORD v = word(table + 4 + 4 * slot);
        if (!v) continue;
        if (read_car(&cars[n], v, (int)slot, !(flags & 0x10), (flags & 0x08) != 0, player, flags, handling)) n++;
    }
    /* Every car of the race is in the group, also the drone cars of the
       tutorial and survival, which have no player updater and so no name. */
    DWORD group_count = word(groups + 4);
    for (DWORD g = 0; g < group_count && g < 16; g++) {
        DWORD table = word(groups + 0x20 + 0x20 * g);
        if (!table) continue;
        for (DWORD slot = 0; slot < 16 && n < max; slot++) {
            DWORD v = word(table + 4 + 4 * slot), seen = 0;
            if (!v) continue;
            for (int j = 0; j < n; j++)
                if (cars[j].vehicle == v) seen = 1;
            if (!seen && read_car(&cars[n], v, (int)slot, 0, 1, 0, 0, handling)) n++;
        }
    }
    return n;
}

/* Race progress, per game-logic index (the slot). */
typedef struct {
    int laps, total_laps, own_total; /* own_total: this slot's own +0x8C, raw */
    float distance, lap_length, time;
    float power; /* cPowerBarOutput +8: power amount, 0..100 (-1 unknown) */
    int power_level; /* amount in thirds: 0..3 (-1 unknown) */
} Progress;

/* cPowerBar's pointer inside cPlayerLogic moves between builds/players
   (the notes' +0xD0 is a PlayerState in this one, the bar is at +0xE8):
   find it by its vtable once per player record and remember the offset. */
static int power_component_offset(DWORD player) {
    static DWORD cached_player, cached_off;
    int off;
    if (player && player == cached_player && cached_off) return (int)cached_off;
    for (off = 0x04; off <= 0x140; off += 4) {
        DWORD p = word(player + off);
        if (p && word(p) == 0x00BA8644u) {
            cached_player = player;
            cached_off = (DWORD)off;
            return off;
        }
    }
    return 0;
}

static int read_progress(Progress *out, int max) {
    if (word(RUN_STATE) != RUN_STATE_VTABLE) return 0;
    DWORD race = word(RUN_STATE + 0x10);
    DWORD sub = race ? word(race + 0x14) : 0;
    DWORD logic = sub ? word(sub + 0xE4) : 0; /* GameLogicNew::cGameLogic */
    if (!logic || word(logic) != 0x00BA9A74u) return 0;
    DWORD n = word(logic + 0x18), players = word(logic + 0x1C); /* count, cPlayerLogic* array */
    if (n == 0 || n > (DWORD)max || !players) return 0;
    for (DWORD i = 0; i < n; i++) {
        Progress *p = &out[i];
        memset(p, 0, sizeof *p);
        p->laps = -1;
        DWORD player = word(players + 4 * i); /* cPlayerLogic, vtable 0xBA63D4 */
        if (word(player) != 0x00BA63D4u) player = 0;
        DWORD track = player ? word(player + 0xB0) : 0;
        DWORD output = track ? word(track + 0x2C) : 0; /* cTrackLogicOutput */
        DWORD laps = player ? word(player + 0xB4) : 0; /* cLaps */
        /* Power: the cPowerBar component at L+0xD0, its output at +0x2C
           (amount float at +8, clamped 0..100 in its update 0x43D0F0;
           a level is a third of that range). */
        p->power = -1;
        p->power_level = -1;
        if (player) {
            int poff = power_component_offset(player);
            DWORD pb = poff ? word(player + poff) : 0;
            DWORD pbo = pb && word(pb) == 0x00BA8644u ? word(pb + 0x2C) : 0;
            float amt;
            if (pbo && word(pbo) == 0x00BA8680u && peek(pbo + 8, &amt, 4) && isfinite(amt) &&
                amt >= -1.0f && amt <= 200.0f) {
                p->power = amt;
                p->power_level = amt < 33.34f ? 0 : amt < 66.68f ? 1 : amt < 99.9f ? 2 : 3;
            }
        }
        if (!output || word(output) != 0x00BA7AB4u || !laps || word(laps) != 0x00BA8DE8u) continue;
        if (!peek(output + 0x24, &p->distance, 4) || !peek(output + 0x2C, &p->lap_length, 4) ||
            !peek(laps + 0x3C, &p->laps, 4) || !peek(laps + 0x8C, &p->total_laps, 4) ||
            !peek(laps + 0xBC, &p->time, 4))
            p->laps = -1;
        p->own_total = p->total_laps;
    }
    /* The local player's own cLaps can hold 0xDEADBEEF for the lap count
       and garbage for the timer (seen online, 2026-12-07): take the race's
       lap count, and the longest timer, from the cars that have them. */
    int total = 0;
    float longest = 0;
    for (DWORD i = 0; i < n; i++) {
        /* The total itself is readable even on sentinel slots
           (all three read laps=-1, total=2 in one race), so take
           it (and the timer) from every slot, sentinel or not.
           (Ported from the server mods copy.) */
        if (out[i].total_laps > 0 && out[i].total_laps < 100) total = out[i].total_laps;
        if (isfinite(out[i].time) && out[i].time > longest && out[i].time < 100000.0f) longest = out[i].time;
    }
    for (DWORD i = 0; i < n; i++) {
        if (out[i].laps < 0) {
            /* Sentinel lap count (all slots can read -1 through lap 1,
               Port Bridge 2026-12-12: timers at 45.8 s, laps still -1):
               lap 0 is the true count both before the start (every
               timer zero) and once a timer runs (lap 1 in progress,
               the first crossing not yet counted). Without this,
               race_clock_running's laps>=0 test never passes on such
               a race and the HUD stays hidden for the whole first lap. */
            out[i].laps = 0;
            if (!(out[i].total_laps > 0 && out[i].total_laps < 100)) out[i].total_laps = total;
            continue;
        }
        if (!(out[i].total_laps > 0 && out[i].total_laps < 100)) out[i].total_laps = total;
        if (!isfinite(out[i].time) || out[i].time < 0 || out[i].time >= 100000.0f) out[i].time = longest;
        if (out[i].laps > 99) out[i].laps = -1;
    }
    return (int)n;
}

/* The lap total more than half of the cars with a sane one hold, two at
   least; 0 when they do not agree. */
static int common_total_laps(const Progress *p, int n) {
    int sane = 0, best = 0, best_count = 0;
    for (int i = 0; i < n; i++) {
        if (p[i].own_total <= 0 || p[i].own_total >= 100) continue;
        sane++;
        int count = 0;
        for (int j = 0; j < n; j++) count += p[j].own_total == p[i].own_total;
        if (count > best_count) {
            best = p[i].own_total;
            best_count = count;
        }
    }
    return best_count >= 2 && best_count * 2 > sane ? best : 0;
}

/* Gear and RPM come from the engine sound's own gearbox (docs/game-internals.md,
   "Gear and engine RPM"): one audio state per engine-sound settings index;
   the player's is the one whose speed matches the car's. */
#define ENGINE_STATES 0x00D8CD50u
#define ENGINE_STRIDE 0x7C8u
typedef struct {
    int gear, gears;
    float rpm, shift_rpm, max_rpm;
} Engine;

static int read_engine(float mph, Engine *e) {
    int best = -1;
    float best_d = 15.0f;
    for (int i = 0; i < 8; i++) {
        DWORD base = ENGINE_STATES + ENGINE_STRIDE * i;
        int gears = (int)word(base + 0x33C);
        float speed;
        if (gears < 1 || gears > 7 || !peek(base + 0x758, &speed, 4) || !isfinite(speed)) continue;
        float d = fabsf(speed - mph);
        if (d < best_d) best_d = d, best = i;
    }
    if (best < 0) best = 0; /* the player's was index 0 when checked */
    DWORD base = ENGINE_STATES + ENGINE_STRIDE * best;
    e->gears = (int)word(base + 0x33C);
    e->gear = (int)word(base + 0x698);
    if (e->gears < 1 || e->gears > 7 || e->gear < 1 || e->gear > e->gears) return 0;
    if (!peek(base + 0x684, &e->rpm, 4) || !peek(base + 0x6B4, &e->shift_rpm, 4)) return 0;
    if (!isfinite(e->rpm) || e->rpm < 0 || e->rpm > 20000) return 0;
    e->max_rpm = 0;
    for (int g = 1; g <= e->gears; g++) {
        float high;
        if (peek(base + 0x328 + 0x2C * g + 0x1C, &high, 4) && isfinite(high) && high < 20000 && high > e->max_rpm)
            e->max_rpm = high;
    }
    if (e->max_rpm < 3000) e->max_rpm = 6000;
    if (e->rpm > e->max_rpm) e->max_rpm = e->rpm;

    /* Past the top of the last gear's band the sound shifts up again without
       a new gear: the gear-up callback (0x85EF00) takes the band's width off
       its speed input and keeps the gear number. Those loops are not gears:
       counting them as heard climbed to 11 in a long slipstream, so the gear
       shown is the gearbox's, and the loops show only on the rev needle. */
    return 1;
}

/* rows: position, left, up, forward; then the two angles */
static float g_cam_angles[2];
static int read_camera(float cam[4][4]) {
    DWORD manager = word(CAMERA_MANAGER);
    if (!manager || !peek(manager + CAMERA_VIEW, cam, 64) ||
        !peek(manager + CAMERA_VIEW + 0x40, g_cam_angles, 8))
        return 0;
    return finite3(cam[0]) && finite3(cam[3]);
}

/* ---- Vector helpers ------------------------------------------------------ */

static float dot3(const float *a, const float *b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
static float len3(const float *a) { return sqrtf(dot3(a, a)); }
static float clampf(float v, float lo, float hi) { return v < lo ? lo : v > hi ? hi : v; }

/* The HUD's own opacity, following the game's car-side HUD: it is gone the
   moment that one stops being drawn, and fades back in when it returns. */
static float g_hud_alpha = 1.0f;
static LONG g_frames;             /* frames presented so far */
static IDirect3DTexture9 *g_movie_tex; /* the car-side HUD movie's texture */
static int g_game_hud_frame = -1; /* the last frame the game drew its HUD quad */

/* Rendering performance (F10 DEBUG, top-right graph): per Present, the
   frame interval and our own draw_overlay submission time in the frame
   that just ended, so the overlay's share of the frame is visible at a
   glance. draw_overlay times itself into perf_ovl_from(); hook_present
   pushes one sample per frame. */
#define PERF_N 240
static float g_perf_frame[PERF_N], g_perf_ovl[PERF_N];
static int g_perf_n, g_perf_head; /* oldest sample at (head - n) mod N */
static LARGE_INTEGER g_perf_freq;
static int g_perf_freq_ok = -1;
static float g_perf_ovl_sum;
static int g_perf_ovl_calls;
static int perf_freq(void) {
    if (g_perf_freq_ok < 0) g_perf_freq_ok = QueryPerformanceFrequency(&g_perf_freq) ? 1 : 0;
    return g_perf_freq_ok;
}
static float perf_delta_ms(const LARGE_INTEGER *a, const LARGE_INTEGER *b) {
    return perf_freq() ? (float)(b->QuadPart - a->QuadPart) * 1000.0f / (float)g_perf_freq.QuadPart : 0.0f;
}
static void perf_ovl_from(const LARGE_INTEGER *t0) {
    LARGE_INTEGER t1;
    QueryPerformanceCounter(&t1);
    g_perf_ovl_sum += perf_delta_ms(t0, &t1);
    g_perf_ovl_calls++;
}
/* Thread census for the debug panel: this process's threads grouped
   by start address (module+RVA, the game's worker threads included),
   with the thread description where the creator set one. A group
   growing frame over frame is the worker-pair degradation signature
   (starts at game+0x1253dc0 / +0x12525e0) made visible. */
#define PERF_MAXTHREADS 512
#define PERF_MAXTGROUPS 24
typedef struct {
    char label[48];
    char name[32];
    int count;
    int delta;     /* growth since the previous snapshot (0 = none) */
    int bad;       /* known worker signature, or growing */
    float cpu_pct; /* share of one core, smoothed since last snapshot */
} PerfThreadGroup;
static PerfThreadGroup g_perf_tgroups[PERF_MAXTGROUPS];
static int g_perf_tgroup_n, g_perf_thread_total;
static DWORD g_perf_thread_tick;
typedef HRESULT(WINAPI *GetThreadDescriptionFn)(HANDLE, PWSTR *);
/* Per-thread start addresses via NtQueryInformationThread class 9
   (ThreadQuerySetWin32StartAddress): the modern SDK's THREADENTRY32
   has no start field. Thread ids come from a Toolhelp snapshot. */
static int perf_thread_list(DWORD *starts, DWORD *tids, ULONGLONG *cpus, int max) {
    typedef LONG(NTAPI *NtQueryInformationThreadFn)(HANDLE, ULONG, PVOID, ULONG, PULONG);
    static NtQueryInformationThreadFn qit;
    static int tried;
    if (!tried) {
        tried = 1;
        HMODULE nt = GetModuleHandleA("ntdll");
        if (nt) qit = (NtQueryInformationThreadFn)(void *)GetProcAddress(nt, "NtQueryInformationThread");
    }
    if (!qit) return -1;
    int n = 0;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snap == INVALID_HANDLE_VALUE) return -1;
    THREADENTRY32 te;
    te.dwSize = sizeof te;
    DWORD pid = GetCurrentProcessId();
    if (Thread32First(snap, &te)) {
        do {
            if (te.th32OwnerProcessID == pid && n < max) {
                DWORD start = 0;
                ULONGLONG cpu = 0;
                HANDLE th = OpenThread(THREAD_QUERY_INFORMATION, FALSE, te.th32ThreadID);
                if (th) {
                    ULONG ret = 0;
                    if (qit(th, 9, &start, sizeof start, &ret) != 0) start = 0;
                    FILETIME ct, et, kt, ut;
                    if (GetThreadTimes(th, &ct, &et, &kt, &ut))
                        cpu = ((ULONGLONG)kt.dwHighDateTime << 32 | kt.dwLowDateTime) +
                              ((ULONGLONG)ut.dwHighDateTime << 32 | ut.dwLowDateTime);
                    CloseHandle(th);
                }
                starts[n] = start;
                cpus[n] = cpu;
                tids[n] = te.th32ThreadID;
                n++;
            }
        } while (Thread32Next(snap, &te));
    }
    CloseHandle(snap);
    return n ? n : -1;
}
static void perf_snapshot_threads(void) {
    DWORD now = GetTickCount();
    if (now - g_perf_thread_tick < 500) return;
    g_perf_thread_tick = now;
    static DWORD starts[PERF_MAXTHREADS], tids[PERF_MAXTHREADS];
    static ULONGLONG cpus[PERF_MAXTHREADS];
    int n = perf_thread_list(starts, tids, cpus, PERF_MAXTHREADS);
    if (n < 0) {
        g_perf_tgroup_n = 0;
        g_perf_thread_total = 0;
        return;
    }
    g_perf_thread_total = n;
    static DWORD gstarts[PERF_MAXTGROUPS];
    static DWORD first_tid[PERF_MAXTGROUPS];
    static ULONGLONG gcpu[PERF_MAXTGROUPS];
    int gn = 0;
    for (int i = 0; i < n; i++) {
        int g;
        for (g = 0; g < gn; g++)
            if (gstarts[g] == starts[i]) break;
        if (g == gn && gn < PERF_MAXTGROUPS) {
            gstarts[gn] = starts[i];
            first_tid[gn] = tids[i];
            g_perf_tgroups[gn].count = 0;
            gcpu[gn] = 0;
            gn++;
        }
        if (g < PERF_MAXTGROUPS) {
            g_perf_tgroups[g].count++;
            gcpu[g] += cpus[i];
        }
    }
    g_perf_tgroup_n = gn;
    static GetThreadDescriptionFn get_desc;
    static int get_desc_tried;
    if (!get_desc_tried) {
        get_desc_tried = 1;
        HMODULE k = GetModuleHandleA("kernel32");
        if (k) get_desc = (GetThreadDescriptionFn)(void *)GetProcAddress(k, "GetThreadDescription");
    }
    for (int g = 0; g < gn; g++) {
        HMODULE hm = NULL;
        char mod[MAX_PATH] = "";
        if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                               (LPCWSTR)(UINT_PTR)gstarts[g], &hm) && hm)
            GetModuleFileNameA(hm, mod, sizeof mod);
        const char *base = strrchr(mod, '\\');
        base = base ? base + 1 : mod;
        if (hm)
            _snprintf(g_perf_tgroups[g].label, sizeof g_perf_tgroups[g].label, "%s+0x%lx", base,
                      (unsigned long)(gstarts[g] - (DWORD)(UINT_PTR)hm));
        else
            _snprintf(g_perf_tgroups[g].label, sizeof g_perf_tgroups[g].label, "0x%lx", (unsigned long)gstarts[g]);
        g_perf_tgroups[g].name[0] = 0;
        if (get_desc) {
            HANDLE th = OpenThread(THREAD_QUERY_LIMITED_INFORMATION, FALSE, first_tid[g]);
            if (th) {
                PWSTR desc = NULL;
                if (SUCCEEDED(get_desc(th, &desc)) && desc) {
                    WideCharToMultiByte(CP_ACP, 0, desc, -1, g_perf_tgroups[g].name,
                                        (int)sizeof g_perf_tgroups[g].name - 1, NULL, NULL);
                    static void(WINAPI *free_desc)(LPVOID);
                    static int free_tried;
                    if (!free_tried) {
                        free_tried = 1;
                        HMODULE ole = GetModuleHandleA("ole32");
                        if (ole) free_desc = (void(WINAPI *)(LPVOID))GetProcAddress(ole, "CoTaskMemFree");
                    }
                    if (free_desc) free_desc(desc);
                }
                CloseHandle(th);
            }
        }
        g_perf_tgroups[g].name[sizeof g_perf_tgroups[g].name - 1] = 0;
        g_perf_tgroups[g].label[sizeof g_perf_tgroups[g].label - 1] = 0;
    }
    { /* Bad/growing marking and CPU share: prev counts/times are kept
         by label across snapshots. A group goes red when it is a known
         worker start or its count rose; cpu_pct is the group's share
         of one core since the last snapshot, smoothed. */
        static char prev_labels[PERF_MAXTGROUPS][48];
        static int prev_counts[PERF_MAXTGROUPS], prev_n;
        static ULONGLONG prev_cpu[PERF_MAXTGROUPS];
        static float prev_pct[PERF_MAXTGROUPS];
        static DWORD prev_tick;
        float wall = prev_n && now > prev_tick ? (float)(now - prev_tick) / 1000.0f : 0.0f;
        for (int g = 0; g < gn; g++) {
            int p = -1;
            for (int q = 0; q < prev_n; q++)
                if (!strcmp(prev_labels[q], g_perf_tgroups[g].label)) p = q;
            int prev = p >= 0 ? prev_counts[p] : 0;
            g_perf_tgroups[g].delta = g_perf_tgroups[g].count - prev;
            float raw = 0.0f;
            if (p >= 0 && wall > 0.0f && gcpu[g] >= prev_cpu[p])
                raw = (float)(gcpu[g] - prev_cpu[p]) / 1.0e7f / wall * 100.0f;
            if (raw > 400.0f) raw = 400.0f;
            g_perf_tgroups[g].cpu_pct = p >= 0 ? 0.65f * prev_pct[p] + 0.35f * raw : raw;
            g_perf_tgroups[g].bad = g_perf_tgroups[g].delta > 0 ||
                                     strstr(g_perf_tgroups[g].label, "1253dc0") ||
                                     strstr(g_perf_tgroups[g].label, "12525e0");
        }
        prev_n = gn;
        prev_tick = now;
        for (int g = 0; g < gn; g++) {
            strncpy(prev_labels[g], g_perf_tgroups[g].label, sizeof prev_labels[g] - 1);
            prev_labels[g][sizeof prev_labels[g] - 1] = 0;
            prev_counts[g] = g_perf_tgroups[g].count;
            prev_cpu[g] = gcpu[g];
            prev_pct[g] = g_perf_tgroups[g].cpu_pct;
        }
    }
    /* Worker-signature groups first (they must never hide below the
       line cap), then most threads first. */
    for (int i = 0; i < gn; i++)
        for (int j = i + 1; j < gn; j++) {
            int wi = strstr(g_perf_tgroups[i].label, "1253dc0") || strstr(g_perf_tgroups[i].label, "12525e0");
            int wj = strstr(g_perf_tgroups[j].label, "1253dc0") || strstr(g_perf_tgroups[j].label, "12525e0");
            if ((wj && !wi) || (wj == wi && g_perf_tgroups[j].count > g_perf_tgroups[i].count)) {
                PerfThreadGroup tmp = g_perf_tgroups[i];
                g_perf_tgroups[i] = g_perf_tgroups[j];
                g_perf_tgroups[j] = tmp;
            }
        }
}

static void perf_avgs(float *frame, float *ovl, float *frame_max) {
    float sf = 0, so = 0, mx = 0;
    for (int i = 0; i < g_perf_n; i++) {
        float f = g_perf_frame[i], o = g_perf_ovl[i];
        if (f > 250.0f) f = 250.0f; /* a load hitch must not swamp the averages */
        sf += f;
        so += o;
        if (f > mx) mx = f;
    }
    *frame = g_perf_n ? sf / g_perf_n : 0;
    *ovl = g_perf_n ? so / g_perf_n : 0;
    *frame_max = mx;
}


/* ---- Batched drawing ----------------------------------------------------- */

typedef struct {
    float x, y, z, rhw;
    DWORD colour;
    float u, v;
} Vtx;
#define VTX_FVF (D3DFVF_XYZRHW | D3DFVF_DIFFUSE | D3DFVF_TEX1)
#define COL(r, g, b, a) D3DCOLOR_ARGB((a), (r), (g), (b))

/* Drawn in this order: panels, map (clipped to its panel), bars, text. */
enum { L_WORLD, L_BG, L_MAP, L_FG, L_TEXT, L_COUNT };
static int g_world_layer = L_MAP; /* where world_line and world_poly draw */
typedef struct {
    Vtx *v;
    int n, cap;
} Layer;
static Layer g_layers[L_COUNT];
static RECT g_map_rect, g_label_bounds;
static float g_map_cut_y = 1e9f; /* screen y of the map disc's flat bottom
                                    (build(): the chord the prompts sit under) */
/* Vertex ranges of L_MAP drawn without blending into the map's render
   target: the road's surface, which replaces the edges under it (only its
   outline stays) and stays see-through. Colours there are premultiplied. */
#define MAX_REPLACE 8
static int g_replace_from[MAX_REPLACE], g_replace_to[MAX_REPLACE], g_replace_count;

static void put(int layer, float x, float y, DWORD colour, float u, float v) {
    Layer *l = &g_layers[layer];
    if (l->n == l->cap) {
        int cap = l->cap ? l->cap * 2 : 4096;
        Vtx *grown = (Vtx *)realloc(l->v, sizeof(Vtx) * cap);
        if (!grown) return;
        l->v = grown;
        l->cap = cap;
    }
    Vtx *o = &l->v[l->n++];
    o->x = x - 0.5f;
    o->y = y - 0.5f;
    o->z = 0.0f;
    o->rhw = 1.0f;
    o->colour = colour;
    o->u = u;
    o->v = v;
}

static void tri(int layer, float x0, float y0, float x1, float y1, float x2, float y2, DWORD c) {
    put(layer, x0, y0, c, 0, 0);
    put(layer, x1, y1, c, 0, 0);
    put(layer, x2, y2, c, 0, 0);
}

static void quad(int layer, const float *xy, DWORD c) { /* 4 points, in order */
    tri(layer, xy[0], xy[1], xy[2], xy[3], xy[4], xy[5], c);
    tri(layer, xy[0], xy[1], xy[4], xy[5], xy[6], xy[7], c);
}

static void rect(int layer, float x, float y, float w, float h, DWORD c) {
    float xy[8] = {x, y, x + w, y, x + w, y + h, x, y + h};
    quad(layer, xy, c);
}

/* Per car slot: how visible its markers are (map and lap bar), easing to
   WRECKED_ALPHA while the car is wrecked and back after the respawn. */
#define WRECKED_ALPHA 0.25f
static float g_car_alpha[16];
static DWORD faded(DWORD c, int slot) {
    float f = slot >= 0 && slot < 16 ? g_car_alpha[slot] : 1.0f;
    return ((DWORD)((c >> 24) * f) << 24) | (c & 0x00FFFFFFu);
}

/* A hexagon, the game's own shape, pointed at the top and bottom (r: centre
   to a point), drawn as its right and left halves. */
static void hexagon(int layer, float x, float y, float r, DWORD c) {
    float hw = r * 0.866f;
    float right[8] = {x, y - r, x + hw, y - r * 0.5f, x + hw, y + r * 0.5f, x, y + r};
    float left[8] = {x, y - r, x, y + r, x - hw, y + r * 0.5f, x - hw, y - r * 0.5f};
    quad(layer, right, c);
    quad(layer, left, c);
}

static void line(int layer, float x0, float y0, float x1, float y1, float width, DWORD c) {
    float dx = x1 - x0, dy = y1 - y0, l = sqrtf(dx * dx + dy * dy);
    if (l < 0.01f) return;
    float nx = -dy / l * width * 0.5f, ny = dx / l * width * 0.5f;
    float xy[8] = {x0 + nx, y0 + ny, x1 + nx, y1 + ny, x1 - nx, y1 - ny, x0 - nx, y0 - ny};
    quad(layer, xy, c);
}

/* ---- Text ---------------------------------------------------------------- */

typedef struct {
    int cell_w, cell_h, cols, rows, w, h, pad;
    WORD advance[95];
    BYTE *alpha;
} Font;
static Font g_font, g_game_atlas; /* g_game_atlas: filled by game_font_thread */
static volatile LONG g_game_font; /* 0 not tried, 1 searching, 2 found, 3 not found, 4 in use */
static IDirect3DTexture9 *g_texture;
static IDirect3DDevice9 *g_texture_device;

static void *load_file(const char *name, size_t *size) {
    char path[MAX_PATH];
    snprintf(path, sizeof path, "%s\\%s", g_dir, name);
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    void *data = n > 0 ? malloc((size_t)n) : NULL;
    if (data && fread(data, 1, (size_t)n, f) != (size_t)n) {
        free(data);
        data = NULL;
    }
    fclose(f);
    if (data) *size = (size_t)n;
    return data;
}

static void load_font(void) {
    size_t size = 0;
    BYTE *data = (BYTE *)load_file("overlay-font.bin", &size);
    WORD h[7];
    if (!data || size < 18 + 190 || memcmp(data, "SSF2", 4) != 0) {
        say("no overlay-font.bin (SSF2): text is off");
        free(data);
        return;
    }
    memcpy(h, data + 4, 14);
    if (size < 18 + 190 + (size_t)h[4] * h[5]) {
        say("overlay-font.bin is short");
        free(data);
        return;
    }
    g_font.cell_w = h[0];
    g_font.cell_h = h[1];
    g_font.cols = h[2];
    g_font.rows = h[3];
    g_font.w = h[4];
    g_font.h = h[5];
    g_font.pad = h[6];
    memcpy(g_font.advance, data + 18, 190);
    g_font.alpha = data + 18 + 190;
    say("font: cells %dx%d, atlas %dx%d", g_font.cell_w, g_font.cell_h, g_font.w, g_font.h);
}

/* ---- The game's own font, from its memory -------------------------------

   The game's Scaleform fonts are objects with the vtable GAME_FONT_VTABLE,
   one per loaded font (found 2026-12-07; docs/game-internals.md, "Fonts"):
     +0x10 ascent, +0x14 descent, +0x18 leading (floats, 1024 units an em)
     +0x20 the name (char *)
     +0x28 glyphs (pointer array), +0x2C their count
     +0x34 code table: u32 count, u32 mask, then mask+1 entries of
           {s32 next (-2 empty), u16 code, u16 glyph}
     +0x38 per glyph 12 bytes: f32 advance (em/1024), then the bounds
   A glyph object holds at +0x30 a pointer to its outline, a SWF DefineFont3
   shape (twentieths of the em/1024 units) after a 2-byte header, 3 bytes
   if the first byte has bit 3 set. Every ASCII glyph of PositecBold-Italic
   matched the font file byte for byte. */

#define GAME_FONT_VTABLE 0x00C3CA7Cu
#define GAME_FONT_NAME "PositecBold-Italic"
#define ATLAS_SIZE 64 /* em height (ascent + descent) of a cell, pixels */

typedef struct {
    const BYTE *p;
    size_t bit, bits;
    int bad;
} Bits;

static unsigned bits_u(Bits *b, int n) {
    unsigned v = 0;
    for (int i = 0; i < n; i++) {
        if (b->bit >= b->bits) {
            b->bad = 1;
            return 0;
        }
        v = v << 1 | (b->p[b->bit >> 3] >> (7 - (b->bit & 7)) & 1);
        b->bit++;
    }
    return v;
}

static int bits_s(Bits *b, int n) {
    unsigned v = bits_u(b, n);
    return n && v >> (n - 1) ? (int)v - (1 << n) : (int)v;
}

typedef struct {
    float x0, y0, x1, y1;
} Edge;

typedef struct {
    Edge *e;
    int n, cap;
} Edges;

static void edge_add(Edges *es, float x0, float y0, float x1, float y1) {
    if (y0 == y1) return;
    if (es->n == es->cap) {
        int cap = es->cap ? es->cap * 2 : 256;
        Edge *e = (Edge *)realloc(es->e, cap * sizeof *e);
        if (!e) return;
        es->e = e;
        es->cap = cap;
    }
    es->e[es->n++] = (Edge){x0, y0, x1, y1};
}

/* A glyph's outline as closed edges, in pixels: (ox, oy) is the origin on
   the baseline, k pixels per shape unit. */
static int glyph_edges(const BYTE *shape, size_t len, float ox, float oy, float k, Edges *es) {
    Bits b = {shape, 0, len * 8, 0};
    int fill_bits = (int)bits_u(&b, 4), line_bits = (int)bits_u(&b, 4);
    float x = 0, y = 0, sx = 0, sy = 0;
    int open = 0;
    for (int guard = 0; guard < 4096 && !b.bad; guard++) {
        if (!bits_u(&b, 1)) {
            unsigned flags = bits_u(&b, 5);
            if (!flags) break;
            if (flags & 1) {
                int n = (int)bits_u(&b, 5);
                if (open) edge_add(es, ox + x * k, oy + y * k, ox + sx * k, oy + sy * k);
                x = sx = (float)bits_s(&b, n);
                y = sy = (float)bits_s(&b, n);
                open = 1;
            }
            if (flags & 2) bits_u(&b, fill_bits);
            if (flags & 4) bits_u(&b, fill_bits);
            if (flags & 8) bits_u(&b, line_bits);
            if (flags & 16) return 0; /* new styles: never in a font */
        } else if (bits_u(&b, 1)) { /* straight */
            int n = (int)bits_u(&b, 4) + 2;
            float nx = x, ny = y;
            if (bits_u(&b, 1)) {
                nx += (float)bits_s(&b, n);
                ny += (float)bits_s(&b, n);
            } else if (bits_u(&b, 1)) {
                ny += (float)bits_s(&b, n);
            } else {
                nx += (float)bits_s(&b, n);
            }
            edge_add(es, ox + x * k, oy + y * k, ox + nx * k, oy + ny * k);
            x = nx;
            y = ny;
        } else { /* quadratic */
            int n = (int)bits_u(&b, 4) + 2;
            float cx = x + (float)bits_s(&b, n), cy = y + (float)bits_s(&b, n);
            float ax = cx + (float)bits_s(&b, n), ay = cy + (float)bits_s(&b, n);
            float px = x, py = y;
            for (int i = 1; i <= 8; i++) {
                float t = i / 8.0f, u = 1 - t;
                float qx = u * u * x + 2 * u * t * cx + t * t * ax, qy = u * u * y + 2 * u * t * cy + t * t * ay;
                edge_add(es, ox + px * k, oy + py * k, ox + qx * k, oy + qy * k);
                px = qx;
                py = qy;
            }
            x = ax;
            y = ay;
        }
    }
    if (open) edge_add(es, ox + x * k, oy + y * k, ox + sx * k, oy + sy * k);
    return !b.bad;
}

static int cmp_float(const void *a, const void *b) {
    float d = *(const float *)a - *(const float *)b;
    return (d > 0) - (d < 0);
}

/* Even-odd fill of the edges into an alpha image: 8 rows a pixel, exact
   coverage across. */
static void fill_edges(const Edges *es, BYTE *alpha, int stride, int w, int h) {
    enum { SUB = 8 };
    float *cover = (float *)calloc((size_t)w, sizeof *cover);
    float *xs = (float *)malloc((size_t)(es->n + 1) * sizeof *xs);
    if (!cover || !xs) {
        free(cover);
        free(xs);
        return;
    }
    for (int py = 0; py < h; py++) {
        memset(cover, 0, (size_t)w * sizeof *cover);
        for (int sub = 0; sub < SUB; sub++) {
            float y = py + (sub + 0.5f) / SUB;
            int n = 0;
            for (int i = 0; i < es->n; i++) {
                const Edge *e = &es->e[i];
                if ((e->y0 <= y) != (e->y1 <= y))
                    xs[n++] = e->x0 + (y - e->y0) * (e->x1 - e->x0) / (e->y1 - e->y0);
            }
            qsort(xs, (size_t)n, sizeof *xs, cmp_float);
            for (int i = 0; i + 1 < n; i += 2) {
                float a = xs[i] < 0 ? 0 : xs[i], z = xs[i + 1] > w ? (float)w : xs[i + 1];
                for (int px = (int)a; px < w && px < z; px++) {
                    float l = px > a ? (float)px : a, r = px + 1 < z ? (float)(px + 1) : z;
                    if (r > l) cover[px] += (r - l) / SUB;
                }
            }
        }
        for (int px = 0; px < w; px++) {
            float c = cover[px] > 1 ? 1 : cover[px];
            alpha[py * stride + px] = (BYTE)(c * 255 + 0.5f);
        }
    }
    free(cover);
    free(xs);
}

static int power_of_two(int n) {
    int p = 1;
    while (p < n) p <<= 1;
    return p;
}

/* The game's font object, or 0: a scan of the game's writable memory. */
static DWORD find_game_font(void) {
    MEMORY_BASIC_INFORMATION mbi;
    DWORD found = 0;
    DWORD buf[4096]; /* 16 KB chunks, read without faulting */
    for (BYTE *a = (BYTE *)0x10000; a < (BYTE *)0x7FFF0000; a = (BYTE *)mbi.BaseAddress + mbi.RegionSize) {
        if (!VirtualQuery(a, &mbi, sizeof mbi)) break;
        if (mbi.State != MEM_COMMIT || mbi.Type != MEM_PRIVATE || mbi.Protect != PAGE_READWRITE) continue;
        BYTE *base = (BYTE *)mbi.BaseAddress;
        SIZE_T len = mbi.RegionSize;
        if (base < a) {
            len -= (SIZE_T)(a - base);
            base = a;
        }
        size_t n = len / 4;
        for (SIZE_T off = 0; off + 4 <= len && !found; off += sizeof buf) {
            SIZE_T want = len - off < sizeof buf ? len - off : sizeof buf;
            SIZE_T got = read_mem((DWORD)(UINT_PTR)(base + off), buf, want);
            size_t cnt = got / 4;
            for (size_t k = 0; k < cnt; k++) {
                size_t i = off / 4 + k;
                if (i + 20 > n) break;
                if (buf[k] != GAME_FONT_VTABLE) continue;
                DWORD candidate = (DWORD)(UINT_PTR)(base + off + 4 * k);
                DWORD nameptr = 0;
                char name[sizeof GAME_FONT_NAME];
                if (peek(candidate + 0x20, &nameptr, 4) && peek(nameptr, name, sizeof name) &&
                    memcmp(name, GAME_FONT_NAME, sizeof name) == 0) {
                    found = candidate;
                    break;
                }
            }
        }
        if (found) break;
    }
    return found;
}

/* Draws the game font's ASCII glyphs into an atlas laid out like
   overlay-font.bin's (make_data.py's font_atlas). */
static int load_game_font(void) {
    DWORD font = find_game_font();
    if (!font) return 0;
    float ascent = 0, descent = 0;
    DWORD glyphs = word(font + 0x28), count = word(font + 0x2C), table = word(font + 0x34),
          advances = word(font + 0x38);
    if (!peek(font + 0x10, &ascent, 4) || !peek(font + 0x14, &descent, 4) || !(ascent > 0) ||
        !(descent >= 0) || ascent + descent > 1e5f || !count || count > 0xFFFF)
        return 0;
    DWORD mask = word(table + 4);
    if (mask > 0xFFFF) return 0;
    int index[95];
    float advance[95];
    for (int c = 0; c < 95; c++) index[c] = -1;
    for (DWORD e = 0; e <= mask; e++) {
        struct {
            int next;
            WORD code, glyph;
        } entry;
        if (!peek(table + 8 + 8 * e, &entry, 8)) return 0;
        if (entry.next != -2 && entry.code >= 32 && entry.code < 127 && entry.glyph < count)
            index[entry.code - 32] = entry.glyph;
    }
    float scale = ATLAS_SIZE / (ascent + descent), widest = 0; /* pixels per em/1024 unit */
    for (int c = 0; c < 95; c++) {
        advance[c] = 0;
        if (index[c] >= 0 && peek(advances + 12 * (DWORD)index[c], &advance[c], 4) && advance[c] > widest &&
            advance[c] < 1e5f)
            widest = advance[c];
    }
    int pad = ATLAS_SIZE / 4, cell_w = (int)(widest * scale) + 2 * pad, cell_h = ATLAS_SIZE + 2;
    int cols = 16, rows = 6, w = power_of_two(cols * cell_w), h = power_of_two(rows * cell_h);
    BYTE *alpha = (BYTE *)calloc((size_t)w * h, 1);
    if (!alpha) return 0;
    Edges es = {0};
    int drawn = 0;
    for (int c = 0; c < 95; c++) {
        DWORD glyph, shape;
        BYTE buf[4096];
        if (index[c] < 0 || !(glyph = word(glyphs + 4 * (DWORD)index[c])) || !(shape = word(glyph + 0x30)) ||
            !peek(shape, buf, 3))
            continue;
        DWORD head = buf[0] & 8 ? 3 : 2;
        size_t len = sizeof buf;
        while (len > 64 && !peek(shape + head, buf, len)) len /= 2; /* near the end of a block */
        if (len <= 64 && !peek(shape + head, buf, len)) continue;
        es.n = 0;
        if (!glyph_edges(buf, len, (float)pad, 1 + ascent * scale, scale / 20, &es)) continue;
        fill_edges(&es, alpha + (c / cols * cell_h) * w + c % cols * cell_w, w, cell_w, cell_h);
        drawn++;
    }
    free(es.e);
    if (drawn < 90) {
        say("game font: only %d of 95 glyphs drawn, not used", drawn);
        free(alpha);
        return 0;
    }
    Font *f = &g_game_atlas;
    f->cell_w = cell_w;
    f->cell_h = cell_h;
    f->cols = cols;
    f->rows = rows;
    f->w = w;
    f->h = h;
    f->pad = pad;
    for (int c = 0; c < 95; c++) f->advance[c] = (WORD)(advance[c] * scale + 0.5f);
    f->alpha = alpha;
    say("font: %s from the game's memory (%p), %d glyphs, cells %dx%d, atlas %dx%d", GAME_FONT_NAME,
        (void *)(UINT_PTR)font, drawn, cell_w, cell_h, w, h);
    return 1;
}

static DWORD WINAPI game_font_thread(LPVOID unused) {
    int ok = 0;
    (void)unused;
    __try {
        ok = load_game_font();
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        say("font: search raised 0x%08lx; text stays off", GetExceptionCode());
        ok = 0;
    }
    InterlockedExchange(&g_game_font, ok ? 2 : 3);
    return 0;
}

/* Looks for the game's font on its own thread: at injection, and again at a
   race's start if it was not there yet (the game loads its fonts early). */
static void want_game_font(void) {
    if (InterlockedCompareExchange(&g_game_font, 1, 0) != 0 && InterlockedCompareExchange(&g_game_font, 1, 3) != 3)
        return;
    HANDLE t = CreateThread(NULL, 0, game_font_thread, NULL, 0, NULL);
    if (t) CloseHandle(t);
    else InterlockedExchange(&g_game_font, 3);
}

static void ensure_texture(IDirect3DDevice9 *device) {
    /* The game's font, once found, replaces overlay-font.bin's atlas here, on
       the thread that draws. */
    if (InterlockedCompareExchange(&g_game_font, 4, 2) == 2) {
        if (g_texture) IDirect3DTexture9_Release(g_texture);
        g_font = g_game_atlas; /* overlay-font.bin's atlas, if loaded, is left (small) */
        g_texture = NULL;
    }
    if (!g_font.alpha || (g_texture && g_texture_device == device)) return;
    /* A texture from another device is leaked rather than released here. */
    g_texture = NULL;
    g_texture_device = device;
    if (FAILED(IDirect3DDevice9_CreateTexture(device, g_font.w, g_font.h, 0, 0, D3DFMT_A8R8G8B8,
                                              D3DPOOL_MANAGED, &g_texture, NULL))) {
        say("CreateTexture failed");
        g_texture = NULL;
        return;
    }
    /* Every mip level, box-filtered from the atlas above it. Text is drawn
       well below the 64 px em the atlas is rasterised at (a 26 ui name is
       20 px at 1080p, 12 px for a prompt label), and sampling only level 0
       lost the thin italic strokes at those sizes. With the chain the
       sampler picks the level near the drawn size instead. */
    const BYTE *src = g_font.alpha;
    int w = g_font.w, h = g_font.h, level = 0;
    BYTE *next = NULL;
    for (;;) {
        D3DLOCKED_RECT locked;
        if (FAILED(IDirect3DTexture9_LockRect(g_texture, (DWORD)level, &locked, NULL, 0))) {
            say("font mip level %d LockRect failed", level);
            break;
        }
        for (int y = 0; y < h; y++) {
            DWORD *row = (DWORD *)((BYTE *)locked.pBits + y * locked.Pitch);
            for (int x = 0; x < w; x++)
                row[x] = ((DWORD)src[y * w + x] << 24) | 0x00FFFFFF;
        }
        IDirect3DTexture9_UnlockRect(g_texture, (DWORD)level);
        if (w == 1 && h == 1) break;
        int nw = w > 1 ? w / 2 : 1, nh = h > 1 ? h / 2 : 1;
        BYTE *down = (BYTE *)malloc((size_t)nw * (size_t)nh);
        if (!down) break;
        for (int y = 0; y < nh; y++) {
            int y0 = h > 1 ? y * 2 : 0, y1 = h > 1 ? y0 + 1 : 0;
            for (int x = 0; x < nw; x++) {
                int x0 = w > 1 ? x * 2 : 0, x1 = w > 1 ? x0 + 1 : 0;
                unsigned sum = (unsigned)src[y0 * w + x0] + (unsigned)src[y0 * w + x1] +
                               (unsigned)src[y1 * w + x0] + (unsigned)src[y1 * w + x1];
                down[y * nw + x] = (BYTE)((sum + 2) >> 2);
            }
        }
        free(next);
        next = down;
        src = next;
        w = nw;
        h = nh;
        level++;
    }
    free(next);
}

static float text_width(float size, const char *s) {
    if (!g_font.cell_h) return 0;
    float w = 0;
    for (; *s; s++) {
        int index = (unsigned char)*s - 32;
        if (index >= 0 && index < 95) w += g_font.advance[index];
    }
    return w * size / g_font.cell_h;
}

/* size is the line height in pixels; returns the x after the text */
static float text(float x, float y, float size, DWORD c, const char *s) {
    if (!g_font.cell_h) return x;
    float scale = size / g_font.cell_h, w = g_font.cell_w * scale, pad = g_font.pad * scale;
    for (; *s; s++) {
        int index = (unsigned char)*s - 32;
        if (index < 0 || index >= 95) continue;
        if (index > 0) {
            float u0 = (float)(index % g_font.cols * g_font.cell_w) / g_font.w;
            float v0 = (float)(index / g_font.cols * g_font.cell_h) / g_font.h;
            float u1 = u0 + (float)g_font.cell_w / g_font.w, v1 = v0 + (float)g_font.cell_h / g_font.h;
            float x0 = x - pad;
            put(L_TEXT, x0, y, c, u0, v0);
            put(L_TEXT, x0 + w, y, c, u1, v0);
            put(L_TEXT, x0 + w, y + size, c, u1, v1);
            put(L_TEXT, x0, y, c, u0, v0);
            put(L_TEXT, x0 + w, y + size, c, u1, v1);
            put(L_TEXT, x0, y + size, c, u0, v1);
        }
        x += g_font.advance[index] * scale;
    }
    return x;
}

/* A fixed cell for each character, so digits changing (a race timer's
   hundredths) do not shift the rest of the number: the widest digit's cell,
   the glyph centred in it. */
static float fixed_advance(float size) {
    if (!g_font.cell_h) return 0;
    WORD widest = 0;
    for (int c = '0'; c <= '9'; c++)
        if (g_font.advance[c - 32] > widest) widest = g_font.advance[c - 32];
    return widest * size / g_font.cell_h;
}

/* Only the digits need a fixed cell: the punctuation (a timer's ':' and '.')
   is narrow, and a digit-wide cell leaves big gaps around it. */
static int fixed_cell(char ch) {
    return ch >= '0' && ch <= '9';
}

static float fixed_width(float size, const char *s) {
    float cell = fixed_advance(size), w = 0;
    for (; *s; s++) {
        int index = (unsigned char)*s - 32;
        if (fixed_cell(*s)) w += cell;
        else if (index >= 0 && index < 95) w += g_font.advance[index] * size / g_font.cell_h;
    }
    return w;
}

static float fixed_text(float x, float y, float size, DWORD c, const char *s) {
    float cell = fixed_advance(size);
    for (; *s; s++) {
        int index = (unsigned char)*s - 32;
        if (index >= 0 && index < 95) {
            char one[2] = {*s, 0};
            float glyph = g_font.advance[index] * size / g_font.cell_h;
            if (fixed_cell(*s)) {
                text(x + (cell - glyph) * 0.5f, y, size, c, one);
                x += cell;
            } else {
                text(x, y, size, c, one);
                x += glyph;
            }
        }
    }
    return x;
}

/* Text with a soft halo, like the game's own HUD lettering. */
static float glow_text(float x, float y, float size, DWORD c, DWORD glow, const char *s) {
    static const float ring[8][2] = {{1, 0}, {-1, 0}, {0, 1}, {0, -1},
                                     {0.7f, 0.7f}, {-0.7f, 0.7f}, {0.7f, -0.7f}, {-0.7f, -0.7f}};
    for (int r = 1; r <= 2; r++) {
        float d = size * 0.035f * r;
        for (int k = 0; k < 8; k++) text(x + ring[k][0] * d, y + ring[k][1] * d, size, glow, s);
    }
    return text(x, y, size, c, s);
}

/* ---- Style: the game's HUD is white, cyan accents, red for the place ---- */

#define C_PANEL COL(6, 14, 26, 150)
#define C_ACCENT COL(47, 211, 245, 255)
#define C_WHITE COL(255, 255, 255, 255)
#define C_LABEL COL(140, 200, 228, 255)
#define C_DIM COL(120, 150, 170, 255)
#define C_RED COL(240, 48, 60, 255)
#define C_DRIFT COL(251, 146, 60, 255)
#define C_TRACK COL(30, 50, 70, 220)

#define C_GLOW COL(47, 211, 245, 34)
#define C_GLOW_RED COL(240, 48, 60, 44)
#define C_AI COL(156, 163, 175, 255)
#define C_PLAYER COL(244, 114, 182, 255)
/* Drones (the unnamed cars of the tutorial and survival) are hazard yellow
   with a black rim on the map, so they read as active and separate from the
   named AI's grey. */
#define C_DRONE COL(250, 204, 21, 255)
#define C_EDGE COL(17, 24, 39, 255) /* black rim under every car marker and box */

/* The one colour for a car, everywhere it is drawn (map markers, world
   projection, standings, lap bar): drones are the unnamed group cars,
   hazard yellow; named AI are grey; other players pink. Only a wreck
   fades a car out, through faded(). */
static DWORD car_colour(const Car *c) {
    if (!c->name[0]) return C_DRONE;
    return c->ai ? C_AI : C_PLAYER;
}

/* A car's map hexagon: a black rim makes every marker stand out. */
static void car_marker(int layer, float x, float y, float r, float edge, const Car *c, int slot) {
    hexagon(layer, x, y, r + edge, faded(C_EDGE, slot));
    hexagon(layer, x, y, r, faded(car_colour(c), slot));
}

/* A ring segment between radii r0 and r1, angles a0 to a1 (radians, screen
   space: 0 to the right, growing clockwise). */
static void arc(int layer, float cx, float cy, float r0, float r1, float a0, float a1, DWORD c) {
    int n = (int)(fabsf(a1 - a0) / 0.04f) + 1;
    for (int i = 0; i < n; i++) {
        float t0 = a0 + (a1 - a0) * i / n, t1 = a0 + (a1 - a0) * (i + 1) / n;
        float xy[8] = {cx + cosf(t0) * r0, cy + sinf(t0) * r0, cx + cosf(t0) * r1, cy + sinf(t0) * r1,
                       cx + cosf(t1) * r1, cy + sinf(t1) * r1, cx + cosf(t1) * r0, cy + sinf(t1) * r0};
        quad(layer, xy, c);
    }
}

/* A panel: translucent navy with a cyan line along its top. */
static void panel(float x, float y, float w, float h, float ui) {
    rect(L_BG, x, y, w, h, C_PANEL);
    rect(L_BG, x, y, w, 3 * ui, C_ACCENT);
}

/* A box with its corners cut by `cut`, shaded from `top` to `bottom`. */
static DWORD mix(DWORD a, DWORD b, float t) {
    DWORD o = 0;
    for (int s = 0; s < 32; s += 8)
        o |= (DWORD)(((a >> s) & 255) + (((int)((b >> s) & 255) - (int)((a >> s) & 255)) * t)) << s;
    return o;
}
static void cut_box(int layer, float x, float y, float w, float h, float cut, DWORD top, DWORD bottom) {
    /* three bands: the middle one full height, the sides cut at the corners */
    float xs[4] = {x, x + cut, x + w - cut, x + w};
    for (int b = 0; b < 3; b++) {
        float y0[2] = {b == 0 ? y + cut : y, b == 2 ? y + cut : y};
        float y1[2] = {b == 0 ? y + h - cut : y + h, b == 2 ? y + h - cut : y + h};
        float x0 = xs[b], x1 = xs[b + 1];
        DWORD c00 = mix(top, bottom, (y0[0] - y) / h), c10 = mix(top, bottom, (y0[1] - y) / h);
        DWORD c11 = mix(top, bottom, (y1[1] - y) / h), c01 = mix(top, bottom, (y1[0] - y) / h);
        put(layer, x0, y0[0], c00, 0, 0);
        put(layer, x1, y0[1], c10, 0, 0);
        put(layer, x1, y1[1], c11, 0, 0);
        put(layer, x0, y0[0], c00, 0, 0);
        put(layer, x1, y1[1], c11, 0, 0);
        put(layer, x0, y1[0], c01, 0, 0);
    }
}

/* A key prompt in the style of the game's own (its pause menu's ESC and
   Enter): a grey key cap with the key's name in white, then what it does in
   the HUD's blue. h: the cap's height. Returns the x after it. */
static float key_prompt(float x, float y, float h, float ui, const char *key, const char *action) {
    float ks = h * 0.5f, kw = text_width(ks, key), w = kw + h * 0.9f;
    if (w < h * 1.3f) w = h * 1.3f;
    float edge = h * 0.07f, cut = h * 0.12f;
    cut_box(L_FG, x, y, w, h, cut, COL(40, 40, 42, 235), COL(20, 20, 22, 235));
    cut_box(L_FG, x + edge, y + edge, w - 2 * edge, h - 2 * edge, cut * 0.7f, COL(138, 138, 140, 245),
            COL(98, 98, 100, 245));
    rect(L_FG, x + edge + cut, y + edge, w - 2 * (edge + cut), 1 * ui, COL(190, 190, 192, 200));
    text(x + (w - kw) * 0.5f, y + (h - ks) * 0.5f, ks, C_WHITE, key);
    if (!action || !*action) return x + w;
    float as = h * 0.62f;
    /* a dark halo keeps it readable over a bright road or sky */
    return glow_text(x + w + h * 0.3f, y + (h - as) * 0.5f, as, C_LABEL, COL(0, 0, 0, 120), action);
}

/* ---- Track ----------------------------------------------------------------- */

/* The road: nodes with edge points, joined by links. Read from the game's
   AI track graph when there is one, else from overlay-track.bin. */
#define MAX_NODES 4096
typedef struct {
    int n, links, from_game;
    float centre[MAX_NODES][3], left[MAX_NODES][3], right[MAX_NODES][3];
    int a[MAX_NODES], b[MAX_NODES];
    BYTE drivable[MAX_NODES]; /* per link: drawn only when set */
} Road;
/* g_model: the website's model from overlay-track.bin, the real road (its
   edges come from where cars drive). g_track: the game's AI track graph,
   what the map draws without overlay-track.bin, on every track: its node
   width is the AI's corridor rather than the road's edge (game-internals.md),
   close enough for a map. */
static Road g_track, g_model;
/* Per model link: the game link nearest its midpoint (-1: none within
   MODEL_LINK_RANGE), so the website's road is drawn only where the game's
   track is open, e.g. the route-change branch only once it is switched to. */
static short g_model_link[MAX_NODES];
/* g_roads: the reconstruction as a graph of the game's own nodes (node index
   = tile key), each node with its two edges from where cars drove on it, so
   roads side by side stay apart. g_road_link: the game link each road link
   is, -1 if the game has none (hidden while the game's graph is read). */
static int model_link_open(int l);
static Road g_roads;
static short g_road_link[MAX_NODES];
/* Whether the file's roads are this track's graph (the file is a
   Downtown reconstruction): set when the game graph is (re)read.
   On other tracks most links match nothing, and the map draws
   the game's own graph instead of Downtown fragments. (Ported
   from the server mods copy.) */
static int g_roads_on_track;
static int road_link_open(int l) {
    int k = g_road_link[l];
    return !g_track.from_game || (k >= 0 && g_track.drivable[k]);
}
/* Whether a link of `road` is drawn: the road graph and the model only
   where the game's track is open there. */
static int link_shown(const Road *road, int l) {
    if (!road->drivable[l]) return 0;
    if (road == &g_roads) return road_link_open(l);
    if (road == &g_model) return model_link_open(l);
    return 1;
}
/* Per road link: its edges as smooth curves (SST4), g_curve_count[l] points
   from g_curve_start[l] in the pool; 0 points: straight from node to node. */
#define MAX_CURVE_POINTS 32768
static float g_curve_left[MAX_CURVE_POINTS][3], g_curve_right[MAX_CURVE_POINTS][3];
static int g_curve_start[MAX_NODES], g_curve_count[MAX_NODES];
#define MODEL_LINK_RANGE 30.0f
static int model_link_open(int l) {
    int k = g_model_link[l];
    return !g_track.from_game || k < 0 || g_track.drivable[k];
}
static float g_width_scale = 0.5f; /* node width +0x40 times this, each side */
static float g_track_fwd[MAX_NODES][3]; /* per game node: its z axis, along the road */
/* Per game link: was drivable at some point in this race. A section that
   opened and closed again (a shortcut) stays on the map in grey; one never
   open (another layout's route) is not drawn at all. */
static BYTE g_track_was_open[MAX_NODES];
/* Whether the player's engine sound has run since the track was loaded: it
   sits at exactly 1000 rpm, silent, through the intro, and leaves it with
   the first revs before the countdown (recorded 2026-12-07). The gauge waits
   for that. */
static int g_engine_live;

/* Every solved tile of the reconstruction, by node index (place | extra << 8):
   joined along the game's open links they draw the tiles the website's roads
   do not cover (the extras: alternative lanes, the route change). */
static float g_tile[MAX_NODES][3];
static BYTE g_tile_ok[MAX_NODES];

/* Adds one polyline of (x, y, z, width) points to g_model as a road. */
static void add_model_line(const float (*pts)[4], int n, int closed) {
    int base = g_model.n;
    if (n < 2 || base + n > MAX_NODES) return;
    for (int i = 0; i < n; i++) {
        int prev = i > 0 ? i - 1 : (closed ? n - 1 : 0);
        int next = i < n - 1 ? i + 1 : (closed ? 0 : i);
        float dx = pts[next][0] - pts[prev][0], dz = pts[next][2] - pts[prev][2];
        float l = sqrtf(dx * dx + dz * dz);
        if (l < 1e-3f) l = 1;
        float half = pts[i][3] * 0.5f, px = -dz / l * half, pz = dx / l * half;
        const float *p = pts[i];
        float *c = g_model.centre[base + i], *lft = g_model.left[base + i], *rgt = g_model.right[base + i];
        c[0] = p[0], c[1] = p[1], c[2] = p[2];
        lft[0] = p[0] + px, lft[1] = p[1], lft[2] = p[2] + pz;
        rgt[0] = p[0] - px, rgt[1] = p[1], rgt[2] = p[2] - pz;
    }
    for (int i = 0; i < n - (closed ? 0 : 1) && g_model.links < MAX_NODES; i++) {
        g_model.a[g_model.links] = base + i;
        g_model.drivable[g_model.links] = 1;
        g_model.b[g_model.links++] = base + (i + 1) % n;
    }
    g_model.n = base + n;
}

static void load_track(void) {
    size_t size = 0, at = 8;
    BYTE *data = (BYTE *)load_file("overlay-track.bin", &size);
    if (data) say("track data from overlay-track.bin next to the DLL (development)");
    DWORD lines = 0, tiles = 0;
    int v4 = data && size >= 8 && memcmp(data, "SST4", 4) == 0;
    int v3 = v4 || (data && size >= 8 && memcmp(data, "SST3", 4) == 0);
    if (!data || size < 8 || (!v3 && memcmp(data, "SST2", 4) != 0)) {
        say("no overlay-track.bin: the map draws the game's own track graph");
        free(data);
        return;
    }
    memcpy(&lines, data + 4, 4);
    g_model.n = g_model.links = 0;
    for (DWORD k = 0; k < lines && at + 8 <= size; k++) {
        DWORD closed, n;
        memcpy(&closed, data + at, 4);
        memcpy(&n, data + at + 4, 4);
        at += 8;
        if (at + (size_t)n * 16 > size) break;
        add_model_line((const float (*)[4])(data + at), (int)n, closed != 0);
        at += (size_t)n * 16;
    }
    if (at + 4 <= size) memcpy(&tiles, data + at, 4), at += 4;
    memset(g_tile_ok, 0, sizeof g_tile_ok);
    int placed = 0;
    for (DWORD k = 0; k < tiles && at + 16 <= size; k++, at += 16) {
        DWORD node;
        memcpy(&node, data + at, 4);
        if (node >= MAX_NODES) continue;
        memcpy(g_tile[node], data + at + 4, 12);
        g_tile_ok[node] = 1;
        placed++;
    }
    DWORD road_nodes = 0, road_links = 0;
    memset(&g_roads, 0, sizeof g_roads);
    if (v3 && at + 4 <= size) memcpy(&road_nodes, data + at, 4), at += 4;
    for (DWORD k = 0; k < road_nodes && at + 28 <= size; k++, at += 28) {
        DWORD node;
        float e[6];
        memcpy(&node, data + at, 4);
        memcpy(e, data + at + 4, 24);
        if (node >= MAX_NODES) continue;
        memcpy(g_roads.left[node], e, 12);
        memcpy(g_roads.right[node], e + 3, 12);
        for (int c = 0; c < 3; c++) g_roads.centre[node][c] = (e[c] + e[c + 3]) * 0.5f;
        if ((int)node >= g_roads.n) g_roads.n = (int)node + 1;
    }
    if (v3 && at + 4 <= size) memcpy(&road_links, data + at, 4), at += 4;
    int pool = 0;
    for (DWORD k = 0; k < road_links && at + 8 <= size && g_roads.links < MAX_NODES; k++) {
        DWORD a, b, points = 0;
        memcpy(&a, data + at, 4);
        memcpy(&b, data + at + 4, 4);
        at += 8;
        if (v4) {
            if (at + 4 > size) break;
            memcpy(&points, data + at, 4);
            at += 4;
            if (at + (size_t)points * 24 > size) break;
        }
        const BYTE *curve = data + at;
        at += (size_t)points * 24;
        if (a >= MAX_NODES || b >= MAX_NODES) continue;
        int l = g_roads.links++;
        g_roads.a[l] = (int)a;
        g_roads.b[l] = (int)b;
        g_roads.drivable[l] = 1;
        g_curve_start[l] = pool;
        g_curve_count[l] = 0;
        if (points >= 2 && pool + (int)points <= MAX_CURVE_POINTS) {
            for (DWORD i = 0; i < points; i++) {
                memcpy(g_curve_left[pool + i], curve + 24 * i, 12);
                memcpy(g_curve_right[pool + i], curve + 24 * i + 12, 12);
            }
            g_curve_count[l] = (int)points;
            pool += (int)points;
        }
    }
    free(data);
    say("track file: %lu roads, %d points, %d tiles, road graph %d links, %d curve points", (unsigned long)lines,
        g_model.n, placed, g_roads.links, pool);
}

/* SSAITrack: statics hold the node array (vtable, data, index; 12 bytes each)
   and the link array (same shape, data starts with its two node objects).
   Node data: orientation quaternion +0x00 (z along the track), position
   +0x10, width +0x40. Link data +0xCC points to its section's entry
   (vtable 0xC64E58, data); section data +0x30 points to a state block whose
   first float is 1.0 while the section is open and 0.0 while it is closed
   (route changes not taken, alternative paths). */
#define TRACK_LINKS 0x00D7083Cu
#define TRACK_NODES 0x00D70840u
#define NODE_VTABLE 0x00C64E3Cu
#define LINK_VTABLE 0x00C64E14u

/* Logs each section's open state when it is first seen and whenever it
   changes, with its first link, so a route change shows in overlay.log. */
static DWORD g_sections_seen[64];
static int g_sections_count;
static void note_section(DWORD section, int from, int to, int open) {
    DWORD *seen = g_sections_seen;
    static BYTE state[64];
    int count = g_sections_count;
    if (!section) return;
    for (int i = 0; i < count; i++)
        if (seen[i] == section) {
            if (state[i] != open) say("track section %d (from link %d->%d) is now %s", i, from, to, open ? "OPEN" : "closed");
            state[i] = (BYTE)open;
            return;
        }
    if (count < 64) {
        if (!open) say("track section %d (from link %d->%d) is closed", count, from, to);
        seen[count] = section;
        state[count] = (BYTE)open;
        g_sections_count = count + 1;
    }
}

/* The game's links as smooth curves: a Hermite curve between the two nodes'
   centres, each node's z axis (along the road) as its tangent, scaled to the
   link's length, and the edges that far either side as the width blends
   from one node to the next. Built when the graph is read anew. */
#define TRACK_CURVE_STEP 4.0f /* metres between curve points */
static float g_tc_left[MAX_CURVE_POINTS][3], g_tc_right[MAX_CURVE_POINTS][3];
static int g_tc_start[MAX_NODES], g_tc_count[MAX_NODES];

static void track_curves(void) {
    int pool = 0, curved = 0;
    for (int l = 0; l < g_track.links; l++) {
        int i = g_track.a[l], j = g_track.b[l];
        const float *p0 = g_track.centre[i], *p1 = g_track.centre[j];
        float d[3], t0[3], t1[3], s0[3], s1[3];
        for (int k = 0; k < 3; k++) {
            d[k] = p1[k] - p0[k];
            s0[k] = g_track.left[i][k] - p0[k];
            s1[k] = g_track.left[j][k] - p1[k];
        }
        float len = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
        g_tc_start[l] = pool;
        g_tc_count[l] = 0;
        if (len < 0.5f || len > 500.0f) continue;
        float dot0 = 0, dot1 = 0, dots = 0;
        for (int k = 0; k < 3; k++) {
            dot0 += g_track_fwd[i][k] * d[k];
            dot1 += g_track_fwd[j][k] * d[k];
            dots += s0[k] * s1[k];
        }
        for (int k = 0; k < 3; k++) {
            t0[k] = (dot0 < 0 ? -1 : 1) * g_track_fwd[i][k] * len;
            t1[k] = (dot1 < 0 ? -1 : 1) * g_track_fwd[j][k] * len;
            if (dots < 0) s1[k] = -s1[k]; /* a node turned the other way: its left is this side's right */
        }
        float h0 = sqrtf(s0[0] * s0[0] + s0[1] * s0[1] + s0[2] * s0[2]);
        float h1 = sqrtf(s1[0] * s1[0] + s1[1] * s1[1] + s1[2] * s1[2]);
        int steps = (int)ceilf(len / TRACK_CURVE_STEP);
        if (steps < 1) steps = 1;
        if (steps > 64) steps = 64;
        if (pool + steps + 1 > MAX_CURVE_POINTS) break;
        for (int st = 0; st <= steps; st++) {
            float t = (float)st / steps, t2 = t * t, t3 = t2 * t;
            float a = 2 * t3 - 3 * t2 + 1, b = t3 - 2 * t2 + t, c = -2 * t3 + 3 * t2, e = t3 - t2;
            float side[3], sl = 0, h = h0 + (h1 - h0) * t;
            for (int k = 0; k < 3; k++) {
                side[k] = s0[k] + (s1[k] - s0[k]) * t;
                sl += side[k] * side[k];
            }
            sl = sqrtf(sl);
            for (int k = 0; k < 3; k++) {
                float centre = a * p0[k] + b * t0[k] + c * p1[k] + e * t1[k];
                float off = sl > 1e-4f ? side[k] * h / sl : 0;
                g_tc_left[pool + st][k] = centre + off;
                g_tc_right[pool + st][k] = centre - off;
            }
        }
        g_tc_count[l] = steps + 1;
        pool += steps + 1;
        curved++;
    }
    say("track curves: %d of %d links, %d points", curved, g_track.links, pool);
}

static void read_track_graph(void) {
    /* Restarting from the results screen keeps the same graph, so the
       previous race's opened-then-closed sections (a shortcut in grey) have
       to be forgotten when the race timer goes back to the start. */
    {
        static float last_time;
        Progress p[16];
        int np = read_progress(p, 16);
        float time = 0;
        for (int i = 0; i < np; i++)
            if (p[i].laps >= 0 && isfinite(p[i].time) && p[i].time > time) time = p[i].time;
        if (last_time > 1.0f && time + 0.5f < last_time) {
            g_sections_count = 0;
            g_engine_live = 0;
            memset(g_track_was_open, 0, sizeof g_track_was_open);
            last_time = time;
        } else if (time > last_time) {
            last_time = time;
        }
    }
    DWORD nodes = word(TRACK_NODES), links = word(TRACK_LINKS);
    if (!nodes || !links) return;
    static DWORD last_nodes;
    int new_graph = nodes != last_nodes;
    if (new_graph) {
        g_sections_count = 0; /* a new race: number its sections afresh */
        mapfeed_reset();
    }
    last_nodes = nodes;
    int n = 0, m = 0;
    for (; n < MAX_NODES; n++) {
        DWORD node = nodes + 12 * n, data;
        float q[4], p[3], width;
        if (word(node) != NODE_VTABLE || word(node + 8) != (DWORD)n) break;
        data = word(node + 4);
        if (!peek(data, q, 16) || !peek(data + 0x10, p, 12) || !peek(data + 0x40, &width, 4)) break;
        /* the node's x axis: q * (1, 0, 0) */
        float ax = 1 - 2 * (q[1] * q[1] + q[2] * q[2]);
        float ay = 2 * (q[0] * q[1] + q[3] * q[2]);
        float az = 2 * (q[0] * q[2] - q[3] * q[1]);
        float half = width * g_width_scale;
        /* and its z axis, q * (0, 0, 1): along the road */
        g_track_fwd[n][0] = 2 * (q[0] * q[2] + q[3] * q[1]);
        g_track_fwd[n][1] = 2 * (q[1] * q[2] - q[3] * q[0]);
        g_track_fwd[n][2] = 1 - 2 * (q[0] * q[0] + q[1] * q[1]);
        memcpy(g_track.centre[n], p, sizeof p);
        g_track.left[n][0] = p[0] + ax * half;
        g_track.left[n][1] = p[1] + ay * half;
        g_track.left[n][2] = p[2] + az * half;
        g_track.right[n][0] = p[0] - ax * half;
        g_track.right[n][1] = p[1] - ay * half;
        g_track.right[n][2] = p[2] - az * half;
    }
    if (n < 2) return;
    for (int i = 0; i < MAX_NODES; i++) {
        DWORD link = links + 12 * i, data = word(link + 4);
        if (word(link) != LINK_VTABLE || word(link + 8) != (DWORD)i || !data) break;
        DWORD from = word(data), to = word(data + 4);
        if (from < nodes || to < nodes) continue;
        DWORD fa = (from - nodes) / 12, ta = (to - nodes) / 12;
        if (fa >= (DWORD)n || ta >= (DWORD)n) continue;
        DWORD section = word(data + 0xCC), state = section ? word(word(section + 4) + 0x30) : 0;
        float open = 1.0f;
        if (state) peek(state, &open, 4);
        note_section(section, (int)fa, (int)ta, open != 0.0f);
        g_track.a[m] = (int)fa;
        g_track.drivable[m] = open != 0.0f;
        g_track.b[m++] = (int)ta;
    }
    if (m == 0) return;
    /* An open section reached only through a closed one (the rest of a route
       change) is not drivable either: keep only links whose start has a
       drivable way in and whose end has a drivable way out. */
    static BYTE in[MAX_NODES], out[MAX_NODES];
    for (int changed = 1; changed;) {
        changed = 0;
        memset(in, 0, sizeof in);
        memset(out, 0, sizeof out);
        for (int l = 0; l < m; l++)
            if (g_track.drivable[l]) in[g_track.b[l]] = out[g_track.a[l]] = 1;
        for (int l = 0; l < m; l++)
            if (g_track.drivable[l] && (!in[g_track.a[l]] || !out[g_track.b[l]])) {
                g_track.drivable[l] = 0;
                changed = 1;
            }
    }
#ifdef OVERLAY_DEV
    {   /* Each link that opens or closes, by its nodes, to check what the
           server learned of the power plays against. */
        static BYTE was[MAX_NODES];
        if (g_track.from_game && g_track.n == n && g_track.links == m)
            for (int l = 0; l < m; l++)
                if (was[l] != g_track.drivable[l])
                    say("road: link %d->%d %s", g_track.a[l], g_track.b[l], g_track.drivable[l] ? "opened" : "closed");
        memcpy(was, g_track.drivable, (size_t)m);
    }
#endif
    static int last_drivable = -1;
    int drivable = 0;
    for (int l = 0; l < m; l++) drivable += g_track.drivable[l];
    if (!g_track.from_game || g_track.n != n || g_track.links != m || drivable != last_drivable)
        say("track graph from the game: %d nodes, %d links, %d drivable", n, m, drivable);
    last_drivable = drivable;
    int remap = new_graph || g_track.n != n || g_track.links != m || !g_track.from_game;
    g_track.n = n;
    g_track.links = m;
    g_track.from_game = 1;
    if (remap) {
        g_engine_live = 0;
        track_curves();
        memset(g_track_was_open, 0, sizeof g_track_was_open);
    }
    /* Loading, the game opens every section, then closes most of them: open
       sections are remembered only from the engine's start, after the intro. */
    if (g_engine_live)
        for (int l = 0; l < m; l++)
            if (g_track.drivable[l]) g_track_was_open[l] = 1;
    if (remap) {
        int matched = 0;
        for (int l = 0; l < g_roads.links; l++) {
            g_road_link[l] = -1;
            for (int k = 0; k < m && g_road_link[l] < 0; k++)
                if (g_track.a[k] == g_roads.a[l] && g_track.b[k] == g_roads.b[l]) g_road_link[l] = (short)k;
            for (int k = 0; k < m && g_road_link[l] < 0; k++) /* driven the other way */
                if (g_track.a[k] == g_roads.b[l] && g_track.b[k] == g_roads.a[l]) g_road_link[l] = (short)k;
            if (g_road_link[l] >= 0) matched++;
        }
        int on_track = g_roads.links && matched * 2 > g_roads.links;
        if (on_track != g_roads_on_track || g_roads.links == 0)
            say("model roads %s this track (%d/%d links matched)", on_track ? "match" : "do not match",
                matched, g_roads.links);
        g_roads_on_track = on_track;
    }
    if (remap)
        for (int l = 0; l < g_model.links; l++) {
            const float *a = g_model.centre[g_model.a[l]], *b = g_model.centre[g_model.b[l]];
            float mx = (a[0] + b[0]) * 0.5f, mz = (a[2] + b[2]) * 0.5f, best = MODEL_LINK_RANGE;
            g_model_link[l] = -1;
            for (int k = 0; k < m; k++) {
                const float *p = g_track.centre[g_track.a[k]], *q = g_track.centre[g_track.b[k]];
                float dx = q[0] - p[0], dz = q[2] - p[2], len2 = dx * dx + dz * dz;
                float t = len2 > 0 ? clampf(((mx - p[0]) * dx + (mz - p[2]) * dz) / len2, 0, 1) : 0;
                float ex = mx - p[0] - t * dx, ez = mz - p[2] - t * dz, d = sqrtf(ex * ex + ez * ez);
                if (d < best) best = d, g_model_link[l] = (short)k;
            }
        }

}

/* The tutorial keeps its drone cars below the track while it stages or
   respots them; drawing those makes them blink in and out under the road.
   An unnamed car this far below the nearest track node is hidden.  The node
   search is wide: the tutorial's staged drones can be 35 m from the nearest
   node in xz while still being under the road. */
#define UNDER_TRACK 20.0f
#define UNDER_TRACK_RANGE 100.0f
static int under_track(const Car *c) {
    if (!g_track.from_game || g_track.n == 0) return 0;
    float best = 1e30f, y = 0;
    for (int i = 0; i < g_track.n; i++) {
        float dx = c->pos[0] - g_track.centre[i][0];
        float dz = c->pos[2] - g_track.centre[i][2];
        float d = dx * dx + dz * dz;
        if (d < best) best = d, y = g_track.centre[i][1];
    }
    return best < UNDER_TRACK_RANGE * UNDER_TRACK_RANGE && c->pos[1] < y - UNDER_TRACK;
}

/* ---- The map's virtual camera ------------------------------------------- */

#define NEAR_Z 0.3f
typedef struct {
    float eye[3], right[3], up[3], dir[3];
    float f, cx, cy, far_z;
    int map; /* the minimap's view */
} View;

static void to_view(const View *v, const float *p, float *o) {
    float r[3] = {p[0] - v->eye[0], p[1] - v->eye[1], p[2] - v->eye[2]};
    o[0] = dot3(r, v->right);
    o[1] = dot3(r, v->up);
    o[2] = dot3(r, v->dir);
}

static void to_screen(const View *v, const float *o, float *xy) {
    xy[0] = v->cx + o[0] / o[2] * v->f;
    xy[1] = v->cy - o[1] / o[2] * v->f;
}

static DWORD fade(const View *v, DWORD c, float depth) {
    float k = clampf((v->far_z - depth) / (v->far_z * 0.35f), 0.0f, 1.0f);
    return (c & 0x00FFFFFF) | ((DWORD)((c >> 24) * k) << 24);
}

static void world_line(const View *v, const float *p, const float *q, float width, DWORD c) {
    float a[3], b[3];
    to_view(v, p, a);
    to_view(v, q, b);
    if ((a[2] < NEAR_Z && b[2] < NEAR_Z) || (a[2] > v->far_z && b[2] > v->far_z)) return;
    if (a[2] < NEAR_Z || b[2] < NEAR_Z) {
        float *in = a[2] < NEAR_Z ? a : b, *out = a[2] < NEAR_Z ? b : a;
        float t = (NEAR_Z - in[2]) / (out[2] - in[2]);
        for (int k = 0; k < 3; k++) in[k] += (out[k] - in[k]) * t;
    }
    float s0[2], s1[2];
    to_screen(v, a, s0);
    to_screen(v, b, s1);
    line(g_world_layer, s0[0], s0[1], s1[0], s1[1], width, fade(v, c, a[2] < b[2] ? a[2] : b[2]));
}

/* The server's solved map over the game's graph, to show where it is wrong:
   its centre line and road widths in magenta, and a red tie from a node it
   places more than 5 m off to where the game has it. Its positions are
   relative to its own first node, so it is shifted by the median difference
   first. */
static ServerMap g_server_map;
static unsigned g_server_seen;
static float g_server_off[3];
static int g_server_at[MAPFEED_NODES]; /* node index -> entry + 1 */

static int by_float(const void *a, const void *b) {
    float x = *(const float *)a, y = *(const float *)b;
    return x < y ? -1 : x > y;
}

static void server_align(void) {
    static float d[3][MAPFEED_NODES], err[MAPFEED_NODES];
    const ServerMap *m = &g_server_map;
    int n = 0, off5 = 0;
    memset(g_server_at, 0, sizeof g_server_at);
    for (int i = 0; i < m->n; i++) {
        int k = m->node[i].index;
        g_server_at[k] = i + 1;
        if (k >= g_track.n) continue;
        for (int c = 0; c < 3; c++) d[c][n] = g_track.centre[k][c] - m->node[i].origin[c];
        n++;
    }
    if (!n) return;
    for (int c = 0; c < 3; c++) {
        qsort(d[c], (size_t)n, sizeof(float), by_float);
        g_server_off[c] = d[c][n / 2];
    }
    n = 0;
    for (int i = 0; i < m->n; i++) {
        int k = m->node[i].index;
        if (k >= g_track.n) continue;
        float sum = 0;
        for (int c = 0; c < 3; c++) {
            float e = m->node[i].origin[c] + g_server_off[c] - g_track.centre[k][c];
            sum += e * e;
        }
        err[n] = sqrtf(sum);
        off5 += err[n] > 5;
        n++;
    }
    qsort(err, (size_t)n, sizeof(float), by_float);
    say("map feed: %d of the game's %d nodes placed; error median %.1f m, 90%% under %.1f m, worst %.1f m, %d over 5 m",
        n, g_track.n, err[n / 2], err[n * 9 / 10], err[n - 1], off5);
}

#ifdef OVERLAY_DEV
/* What the game collides with, read live from its Havok 5.5 world (checked in
   a Downtown detonator lap, 2026-12-22: power plays move bodies, here a
   dropped crane piece and collapsing footbridges, and add debris). The world
   pointer is static; bodies hang off its simulation islands. Walls of the
   mesh shapes are drawn by their foot, other shapes as boxes, and a body that
   has left where it was first seen in its own colour. */
#define HK_WORLD 0x00D9A1F8u
#define WALL_MESHES 64
#define WALL_BODIES 1024
/* Around your car: how far the map and the screen show walls and boxes, how
   far above or below a wall may stand, and how many edges one view takes. */
#define WALL_RANGE 100.0f
#define WALL_RANGE_SCREEN 45.0f
#define WALL_BOXES 400
typedef struct { DWORD body, shape; float at[3]; int moved; } WallBody;
static DWORD g_wall_mesh[WALL_MESHES];
static WallBody g_wall_body[WALL_BODIES];
static int g_wall_meshes, g_wall_bodies;
static DWORD g_wall_world;
static float g_wall_from[3]; /* your car: set before drawing */
static int g_wall_screen;
/* Boxes wait until every wall near you is known. */
static struct { float t[16], centre[3], half[3], width; DWORD colour; int flagged; } g_wall_box[WALL_BOXES];
static int g_wall_box_count;

/* What can be seen from your car: rays against every triangle of the fixed
   meshes, found through a grid seen from above. */
#define SIGHT_CELL 8.0f
#define SIGHT_SIDE 512
#define SIGHT_TRIS 600000
static float (*g_tri)[9];
static int g_tri_count, g_tri_room;
static int *g_cell_start, *g_cell_tri;
static float g_grid_x, g_grid_z;
static int g_grid_w, g_grid_h, g_grid_of; /* triangles the grid was built from */

static void sight_forget(void) {
    free(g_tri);
    free(g_cell_start);
    free(g_cell_tri);
    g_tri = NULL;
    g_cell_start = g_cell_tri = NULL;
    g_tri_count = g_tri_room = g_grid_of = g_grid_w = g_grid_h = 0;
}

static void sight_add(const float *a, const float *b, const float *c) {
    if (g_tri_count == g_tri_room) {
        int room = g_tri_room ? g_tri_room * 2 : 4096;
        if (room > SIGHT_TRIS) return;
        float(*more)[9] = (float(*)[9])realloc(g_tri, (size_t)room * sizeof *more);
        if (!more) return;
        g_tri = more;
        g_tri_room = room;
    }
    float *t = g_tri[g_tri_count++];
    memcpy(t, a, 12);
    memcpy(t + 3, b, 12);
    memcpy(t + 6, c, 12);
}

static int sight_cell(float v, float origin, int cells) {
    int i = (int)floorf((v - origin) / SIGHT_CELL);
    return i < 0 ? 0 : i >= cells ? cells - 1 : i;
}

/* Every cell a triangle's bounds touch lists it. Only the window `from` to
   `till` (x, z) is gridded: the collision meshes include backdrop kilometres
   out. */
static int sight_outside(const float *t, const float *from, const float *till) {
    return fmaxf(t[0], fmaxf(t[3], t[6])) < from[0] || fminf(t[0], fminf(t[3], t[6])) > till[0] ||
           fmaxf(t[2], fmaxf(t[5], t[8])) < from[1] || fminf(t[2], fminf(t[5], t[8])) > till[1];
}

static void sight_build(const float *from, const float *till) {
    if (g_grid_of == g_tri_count) return;
    g_grid_of = g_tri_count;
    free(g_cell_start);
    free(g_cell_tri);
    g_cell_start = g_cell_tri = NULL;
    g_grid_x = from[0];
    g_grid_z = from[1];
    float wide = (till[0] - from[0]) / SIGHT_CELL, high = (till[1] - from[1]) / SIGHT_CELL;
    if (!(wide >= 0.0f && wide < SIGHT_SIDE && high >= 0.0f && high < SIGHT_SIDE)) return;
    g_grid_w = (int)wide + 1;
    g_grid_h = (int)high + 1;
    int cells = g_grid_w * g_grid_h;
    g_cell_start = (int *)calloc((size_t)cells + 1, sizeof(int));
    if (!g_cell_start) return;
    for (int pass = 0; pass < 2; pass++) {
        for (int i = 0; i < g_tri_count; i++) {
            const float *t = g_tri[i];
            if (sight_outside(t, from, till)) continue;
            float x0 = fminf(t[0], fminf(t[3], t[6])), x1 = fmaxf(t[0], fmaxf(t[3], t[6]));
            float z0 = fminf(t[2], fminf(t[5], t[8])), z1 = fmaxf(t[2], fmaxf(t[5], t[8]));
            for (int z = sight_cell(z0, g_grid_z, g_grid_h); z <= sight_cell(z1, g_grid_z, g_grid_h); z++)
                for (int x = sight_cell(x0, g_grid_x, g_grid_w); x <= sight_cell(x1, g_grid_x, g_grid_w); x++) {
                    int c = z * g_grid_w + x;
                    if (!pass)
                        g_cell_start[c]++;
                    else
                        g_cell_tri[--g_cell_start[c]] = i;
                }
        }
        if (!pass) {
            for (int c = 1; c <= cells; c++) g_cell_start[c] += g_cell_start[c - 1];
            g_cell_tri = (int *)malloc(((size_t)g_cell_start[cells] + 1) * sizeof(int));
            if (!g_cell_tri) {
                free(g_cell_start);
                g_cell_start = NULL;
                return;
            }
        }
    }
}

/* Where along `d` from `o` the plane of triangle `t` is. */
static float sight_along(const float *t, const float *o, const float *d) {
    float e1[3] = {t[3] - t[0], t[4] - t[1], t[5] - t[2]}, e2[3] = {t[6] - t[0], t[7] - t[1], t[8] - t[2]};
    float x = e1[1] * e2[2] - e1[2] * e2[1], y = e1[2] * e2[0] - e1[0] * e2[2], z = e1[0] * e2[1] - e1[1] * e2[0];
    return ((t[0] - o[0]) * x + (t[1] - o[1]) * y + (t[2] - o[2]) * z) / (d[0] * x + d[1] * y + d[2] * z);
}

/* Whether the segment from `o` along `d` meets triangle `t` before `end` of
   its length. */
static int sight_blocked_by(const float *t, const float *o, const float *d, float end) {
    float e1[3] = {t[3] - t[0], t[4] - t[1], t[5] - t[2]}, e2[3] = {t[6] - t[0], t[7] - t[1], t[8] - t[2]};
    float p[3] = {d[1] * e2[2] - d[2] * e2[1], d[2] * e2[0] - d[0] * e2[2], d[0] * e2[1] - d[1] * e2[0]};
    float det = e1[0] * p[0] + e1[1] * p[1] + e1[2] * p[2];
    if (fabsf(det) < 1e-6f) return 0;
    float s[3] = {o[0] - t[0], o[1] - t[1], o[2] - t[2]};
    float u = (s[0] * p[0] + s[1] * p[1] + s[2] * p[2]) / det;
    if (u < 0.0f || u > 1.0f) return 0;
    float q[3] = {s[1] * e1[2] - s[2] * e1[1], s[2] * e1[0] - s[0] * e1[2], s[0] * e1[1] - s[1] * e1[0]};
    float v = (d[0] * q[0] + d[1] * q[1] + d[2] * q[2]) / det;
    if (v < 0.0f || u + v > 1.0f) return 0;
    float along = (e2[0] * q[0] + e2[1] * q[1] + e2[2] * q[2]) / det;
    return along > 0.001f && along < end;
}

static int sight_upright(const float *t) {
    float e1[3] = {t[3] - t[0], t[4] - t[1], t[5] - t[2]}, e2[3] = {t[6] - t[0], t[7] - t[1], t[8] - t[2]};
    float x = e1[1] * e2[2] - e1[2] * e2[1], y = e1[2] * e2[0] - e1[0] * e2[2], z = e1[0] * e2[1] - e1[1] * e2[0];
    return y * y < 0.25f * (x * x + y * y + z * z);
}

/* How far along the segment from `from` to `to` the first face is, as a
   fraction, or 1: any face, or only upright ones. Walks the grid cells under
   the line. */
static float sight_first(const float *from, const float *to, int walls) {
    if (!g_cell_start) return 1.0f;
    float d[3] = {to[0] - from[0], to[1] - from[1], to[2] - from[2]};
    float best = 1.0f;
    int x = (int)floorf((from[0] - g_grid_x) / SIGHT_CELL), z = (int)floorf((from[2] - g_grid_z) / SIGHT_CELL);
    int sx = d[0] > 0 ? 1 : -1, sz = d[2] > 0 ? 1 : -1;
    float dx = fabsf(d[0]) > 1e-6f ? SIGHT_CELL / fabsf(d[0]) : 1e30f;
    float dz = fabsf(d[2]) > 1e-6f ? SIGHT_CELL / fabsf(d[2]) : 1e30f;
    float nx = fabsf(d[0]) > 1e-6f ? (g_grid_x + (float)(x + (sx > 0)) * SIGHT_CELL - from[0]) / d[0] : 1e30f;
    float nz = fabsf(d[2]) > 1e-6f ? (g_grid_z + (float)(z + (sz > 0)) * SIGHT_CELL - from[2]) / d[2] : 1e30f;
    for (int step = 0; step < 2 * SIGHT_SIDE; step++) {
        if (x >= 0 && x < g_grid_w && z >= 0 && z < g_grid_h) {
            int c = z * g_grid_w + x;
            for (int i = g_cell_start[c]; i < g_cell_start[c + 1]; i++) {
                const float *t = g_tri[g_cell_tri[i]];
                if ((!walls || sight_upright(t)) && sight_blocked_by(t, from, d, best)) best = sight_along(t, from, d);
            }
        }
        if (fminf(nx, nz) > best) break;
        if (nx < nz)
            x += sx, nx += dx;
        else
            z += sz, nz += dz;
    }
    return best;
}

/* Nothing between the two points, short of the last 0.4 m (the thing looked
   at). */
static int sight_clear(const float *from, const float *to) {
    float x = to[0] - from[0], y = to[1] - from[1], z = to[2] - from[2];
    float length = sqrtf(x * x + y * y + z * z);
    return length < 0.5f || sight_first(from, to, 0) >= 1.0f - 0.4f / length;
}

/* The class from MSVC's run-time type information. */
static void hk_class(DWORD object, char *out, int size) {
    DWORD vt = word(object), type = vt ? word(word(vt - 4) + 12) : 0;
    out[0] = 0;
    if (type && peek(type + 8, out, (DWORD)size - 1)) out[size - 1] = 0;
    else out[0] = 0;
}

/* A point of a body's own frame in the world: t holds the three columns of
   the rotation and the position, four floats each. */
static void hk_place(const float *t, const float *p, float *out) {
    for (int k = 0; k < 3; k++) out[k] = t[12 + k] + t[k] * p[0] + t[4 + k] * p[1] + t[8 + k] * p[2];
}

/* A box as triangles: corners 0-7 by bit (x, y, z). */
static void sight_box(const float (*corner)[3]) {
    static const int face[6][4] = {{0, 2, 6, 4}, {1, 3, 7, 5}, {0, 1, 5, 4}, {2, 3, 7, 6}, {0, 1, 3, 2}, {4, 5, 7, 6}};
    for (int f = 0; f < 6; f++) {
        sight_add(corner[face[f][0]], corner[face[f][1]], corner[face[f][2]]);
        sight_add(corner[face[f][0]], corner[face[f][2]], corner[face[f][3]]);
    }
}

/* The other half of a mesh shape: lists of convex shapes, which is what the
   roadside furniture (rails, posts) is made of. Each as its bounding box. */
static void wall_pieces(DWORD shape, const float *place) {
    DWORD parts = word(shape + 88), n = word(shape + 92);
    for (DWORD p = 0; parts && p < n && p < 256; p++) {
        float part[16];
        DWORD list = word(parts + 64 * p + 16), count = word(parts + 64 * p + 20);
        if (!peek(parts + 64 * p, part, sizeof part)) break;
        const float *q = part + 8, *move = part + 12;
        for (DWORD i = 0; list && i < count && i < 2048; i++) {
            DWORD piece = word(list + 4 * i);
            float own[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1}, half[3], centre[3] = {0};
            char type[48];
            hk_class(piece, type, sizeof type);
            if (strstr(type, "hkpConvexTransformShape")) {
                if (!peek(piece + 32, own, sizeof own)) continue;
                piece = word(piece + 24);
                hk_class(piece, type, sizeof type);
            }
            int hull = strstr(type, "hkpConvexVerticesShape") != NULL;
            if (!hull && !strstr(type, "hkpBoxShape")) continue;
            if (!peek(piece + 32, half, 12) || (hull && !peek(piece + 48, centre, 12))) continue;
            float corner[8][3];
            for (int c = 0; c < 8; c++) {
                float local[3], in_part[3], turned[3], cross[3];
                for (int k = 0; k < 3; k++) local[k] = centre[k] + ((c >> k & 1) ? half[k] : -half[k]);
                hk_place(own, local, in_part);
                /* by the part's quaternion, then its offset */
                for (int k = 0; k < 3; k++) {
                    int a = (k + 1) % 3, b = (k + 2) % 3;
                    cross[k] = 2.0f * (q[a] * in_part[b] - q[b] * in_part[a]);
                }
                for (int k = 0; k < 3; k++) {
                    int a = (k + 1) % 3, b = (k + 2) % 3;
                    turned[k] = in_part[k] + q[3] * cross[k] + q[a] * cross[b] - q[b] * cross[a] + move[k];
                }
                hk_place(place, turned, corner[c]);
            }
            sight_box((const float (*)[3])corner);
        }
    }
}

/* A fixed mesh's triangles, kept in the world: what hides things and where
   the road ends. Each shape once; they do not change. */
static void wall_mesh(DWORD shape, const float *place) {
    for (int i = 0; i < g_wall_meshes; i++)
        if (g_wall_mesh[i] == shape) return;
    if (g_wall_meshes == WALL_MESHES) return;
    g_wall_mesh[g_wall_meshes++] = shape;
    wall_pieces(shape, place);
    DWORD parts = word(shape + 80), n = word(shape + 84);
    for (DWORD p = 0; parts && p < n && p < 64; p++) {
        BYTE r[64];
        if (!peek(parts + 64 * p, r, sizeof r)) break;
        DWORD tris = *(DWORD *)(r + 16), vb = *(DWORD *)(r + 20), vs = *(DWORD *)(r + 24);
        DWORD nv = *(DWORD *)(r + 28), ib = *(DWORD *)(r + 48), is = *(DWORD *)(r + 52);
        int wide = r[56] != 1; /* 32-bit indices */
        if (!vb || !ib || vs < 12 || vs > 64 || !nv || nv > 200000 || !tris || tris > 400000 ||
            is < (wide ? 12u : 6u) || is > 64)
            continue;
        BYTE *v = (BYTE *)malloc((size_t)vs * nv), *x = (BYTE *)malloc((size_t)is * tris);
        if (v && x && peek(vb, v, vs * (nv - 1) + 12) && peek(ib, x, is * (tris - 1) + (wide ? 12 : 6)))
            for (DWORD t = 0; t < tris; t++) {
                float w[3][3];
                int bad = 0;
                for (int k = 0; k < 3; k++) {
                    DWORD at = wide ? ((DWORD *)(x + is * t))[k] : ((WORD *)(x + is * t))[k];
                    if (at >= nv)
                        bad = 1;
                    else
                        hk_place(place, (const float *)(v + vs * at), w[k]);
                }
                if (!bad) sight_add(w[0], w[1], w[2]);
            }
        free(v);
        free(x);
    }
}

static void wall_box(const View *v, const float *t, const float *centre, const float *half, float width, DWORD colour) {
    float p[8][3];
    for (int i = 0; i < 8; i++) {
        float local[3];
        for (int k = 0; k < 3; k++) local[k] = centre[k] + ((i >> k & 1) ? half[k] : -half[k]);
        hk_place(t, local, p[i]);
    }
    for (int i = 0; i < 8; i++)
        for (int bit = 1; bit < 8; bit <<= 1)
            if (!(i & bit)) world_line(v, p[i], p[i | bit], width, colour);
}

static void wall_later(const float *t, const float *centre, const float *half, float width, DWORD colour, int flagged) {
    if (g_wall_box_count == WALL_BOXES) return;
    int i = g_wall_box_count++;
    memcpy(g_wall_box[i].t, t, sizeof g_wall_box[i].t);
    memcpy(g_wall_box[i].centre, centre, 12);
    memcpy(g_wall_box[i].half, half, 12);
    g_wall_box[i].width = width;
    g_wall_box[i].colour = colour;
    /* Small scripted bits (rotor tips) are not worth showing everywhere. */
    g_wall_box[i].flagged = flagged && fmaxf(half[0], fmaxf(half[1], half[2])) >= 0.75f;
}

/* A box as a solid, shaded brick: its six faces, far ones first. */
static void wall_brick(const View *v, const float *t, const float *centre, const float *half, DWORD colour) {
    static const int face[6][4] = {{0, 2, 6, 4}, {1, 3, 7, 5}, {0, 1, 5, 4}, {2, 3, 7, 6}, {0, 1, 3, 2}, {4, 5, 7, 6}};
    static const float shade[6] = {0.55f, 0.7f, 0.4f, 1.0f, 0.6f, 0.8f};
    float screen[8][2], depth[8];
    for (int i = 0; i < 8; i++) {
        float local[3], world[3], seen[3];
        for (int k = 0; k < 3; k++) local[k] = centre[k] + ((i >> k & 1) ? half[k] : -half[k]);
        hk_place(t, local, world);
        to_view(v, world, seen);
        if (seen[2] < NEAR_Z || seen[2] > v->far_z) return;
        depth[i] = seen[2];
        to_screen(v, seen, screen[i]);
    }
    int order[6] = {0, 1, 2, 3, 4, 5};
    float far_of[6];
    for (int f = 0; f < 6; f++) far_of[f] = depth[face[f][0]] + depth[face[f][1]] + depth[face[f][2]] + depth[face[f][3]];
    for (int i = 1; i < 6; i++)
        for (int j = i; j > 0 && far_of[order[j]] > far_of[order[j - 1]]; j--) {
            int swap = order[j];
            order[j] = order[j - 1];
            order[j - 1] = swap;
        }
    for (int i = 0; i < 6; i++) {
        int f = order[i];
        float xy[8];
        for (int k = 0; k < 4; k++) xy[2 * k] = screen[face[f][k]][0], xy[2 * k + 1] = screen[face[f][k]][1];
        float s = shade[f];
        DWORD c = (colour & 0xFF000000u) | ((DWORD)((float)(colour >> 16 & 255) * s) << 16) |
                  ((DWORD)((float)(colour >> 8 & 255) * s) << 8) | (DWORD)((float)(colour & 255) * s);
        quad(g_world_layer, xy, fade(v, c, depth[face[f][0]]));
    }
}

/* Far boxes first, so near bricks cover them. */
static const View *g_brick_view;
static int by_distance(const void *a, const void *b) {
    const float *p = g_brick_view->eye;
    float d[2];
    for (int n = 0; n < 2; n++) {
        int i = *(const int *)(n ? b : a);
        float at[3];
        hk_place(g_wall_box[i].t, g_wall_box[i].centre, at);
        d[n] = (at[0] - p[0]) * (at[0] - p[0]) + (at[2] - p[2]) * (at[2] - p[2]);
    }
    return d[0] > d[1] ? -1 : d[0] < d[1] ? 1 : 0;
}

static void draw_body(const View *v, float ui, DWORD body) {
    DWORD shape = word(body + 16);
    float t[16];
    if (!shape || !peek(body + 224, t, sizeof t) || !finite3(t + 12)) return;
    WallBody *seen = NULL;
    for (int i = 0; i < g_wall_bodies && !seen; i++)
        if (g_wall_body[i].body == body) seen = &g_wall_body[i];
    if (!seen && g_wall_bodies < WALL_BODIES) {
        seen = &g_wall_body[g_wall_bodies++];
        *seen = (WallBody){.body = body, .shape = shape, .at = {t[12], t[13], t[14]}};
    }
    char name[48] = {0}, type[48];
    DWORD at = word(body + 112);
    if (at && !peek(at, name, sizeof name - 1)) name[0] = 0;
    if (seen && !seen->moved && (fabsf(t[12] - seen->at[0]) + fabsf(t[13] - seen->at[1]) + fabsf(t[14] - seen->at[2]) > 2.0f)) {
        seen->moved = 1;
        if (strcmp(name, "primitive"))
            say("world: %s moved from %.0f %.0f %.0f to %.0f %.0f %.0f", name[0] ? name : "(unnamed)",
                (double)seen->at[0], (double)seen->at[1], (double)seen->at[2], (double)t[12], (double)t[13], (double)t[14]);
    }
    /* Only what does not give way. A moving-physics body is pushed aside:
       loose props (layer 2, 2 to 120 units beside a car's 1600), debris
       (layer 18) and the cars themselves, which have their own boxes. What
       is left is scripted or fixed, and the game's export record for a
       scripted body (type 4, pointing back at it) has the flag its AI steers
       around: on the road, the bus among a power play's clutter. */
    BYTE motion = 0, avoided = 0;
    peek(body + 216, &motion, 1);
    DWORD record = word(body + 12);
    if (record && word(record) == 4 && word(record + 4) == body) peek(record + 8, &avoided, 1);
    DWORD layer = word(body + 44) & 31;
    if (motion == 7) {
        /* Fixed geometry, whatever its layer (the furniture is on the props'). */
        DWORD mesh = shape;
        hk_class(mesh, type, sizeof type);
        if (strstr(type, "hkpMoppBvTreeShape")) {
            mesh = word(mesh + 52);
            hk_class(mesh, type, sizeof type);
        }
        if (strstr(type, "ExtendedMeshShape")) wall_mesh(mesh, t);
    }
    if (avoided != 1 && ((motion >= 1 && motion <= 5) || layer == 2 || layer == 18)) return;
    /* Scripted pieces (layer 19) are what a power play throws at you. The
       flag is what the game's AI steers around, not all that hurts: AI cars
       regularly crash into the 14 m buses, which have it clear. Red: the AI
       dodges it; orange: the AI drives into it. */
    /* And what has moved since first seen (pink): in play, those are almost
       always deadly, the still ones (blue) mostly harmless. */
    int moved = seen && seen->moved;
    int hazard = avoided == 1 || moved || (motion == 6 && layer == 19);
    /* Anything else is inert until it moves (and was noted above, to tell). */
    if (!hazard) return;
    DWORD colour = avoided == 1 ? COL(255, 40, 40, 255)
                   : moved      ? COL(255, 90, 255, 240)
                                : COL(255, 150, 20, 255);
    float width = 3.5f * ui;
    float range = g_wall_screen ? WALL_RANGE_SCREEN : WALL_RANGE;
    hk_class(shape, type, sizeof type);
    if (strstr(type, "hkpMoppBvTreeShape")) {
        shape = word(shape + 52);
        hk_class(shape, type, sizeof type);
    }
    float half[4], centre[4] = {0};
    if (strstr(type, "ExtendedMeshShape")) {
        /* A scripted mesh is an object (a bus is one): box it whole. The
           fixed ones are the road's own walls. */
        if (motion == 6 || avoided == 1 || moved) {
            if (peek(shape + 48, half, 12) && peek(shape + 64, centre, 12))
                wall_later(t, centre, half, width, colour, hazard);
            return;
        }
    } else if (strstr(type, "hkpBoxShape")) {
        if (peek(shape + 32, half, 12)) wall_later(t, centre, half, width, colour, hazard);
    } else if (strstr(type, "hkpConvexVerticesShape")) {
        if (peek(shape + 32, half, 12) && peek(shape + 48, centre, 12)) wall_later(t, centre, half, width, colour, hazard);
    } else if (strstr(type, "hkpListShape")) {
        if (peek(shape + 48, half, 12) && peek(shape + 64, centre, 12)) wall_later(t, centre, half, width, colour, hazard);
    } else if (strstr(type, "hkpCylinderShape")) {
        float a[4], b[4], p[3], q[3];
        if (!peek(shape + 32, a, 12) || !peek(shape + 48, b, 12)) return;
        hk_place(t, a, p);
        hk_place(t, b, q);
        world_line(v, p, q, 3.0f * ui, colour);
    }
}

/* The road's height around a spot, seen from above: the lowest of the AI
   road's nodes within 30 m (where roads cross over, the lower one), else the
   nearest node's. */
static float road_height(const float *at) {
    float low = 1e9f, nearest = 1e12f, height = -1e9f;
    for (int i = 0; i < g_track.n; i++) {
        float dx = g_track.centre[i][0] - at[0], dz = g_track.centre[i][2] - at[2], d = dx * dx + dz * dz;
        if (d < 900.0f && g_track.centre[i][1] < low) low = g_track.centre[i][1];
        if (d < nearest) nearest = d, height = g_track.centre[i][1];
    }
    return low < 1e9f ? low : height;
}

static void draw_walls(const View *v, float ui) {
    DWORD world = word(HK_WORLD);
    if (world != g_wall_world) {
        g_wall_world = world;
        g_wall_meshes = g_wall_bodies = 0;
        sight_forget();
    }
    if (!world) return;
    g_wall_box_count = 0;
    /* The fixed island, then the arrays of active and inactive ones. */
    DWORD lists[2][2] = {{word(world + 0x28), word(world + 0x2C)}, {word(world + 0x34), word(world + 0x38)}};
    for (int list = -1; list < 2; list++) {
        DWORD islands = list < 0 ? 1 : lists[list][1];
        for (DWORD i = 0; i < islands && i < 2048; i++) {
            DWORD island = list < 0 ? word(world + 0x20) : word(lists[list][0] + 4 * i);
            DWORD bodies = word(island + 0x48), n = word(island + 0x4C);
            for (DWORD b = 0; bodies && b < n && b < 2048; b++) draw_body(v, ui, word(bodies + 4 * b));
        }
    }
    if (g_track.n) {
        float lo[2] = {1e9f, 1e9f}, hi[2] = {-1e9f, -1e9f};
        for (int i = 0; i < g_track.n; i++)
            for (int k = 0; k < 2; k++) {
                float at = g_track.centre[i][2 * k];
                lo[k] = fminf(lo[k], at - 300.0f), hi[k] = fmaxf(hi[k], at + 300.0f);
            }
        sight_build(lo, hi);
    }
    float from[3] = {g_wall_from[0], g_wall_from[1] + 1.2f, g_wall_from[2]};
    /* Obstacles out of sight are left out; a flagged hazard never is. On the
       map they are solid bricks. */
    int order[WALL_BOXES];
    for (int n = 0; n < g_wall_box_count; n++) order[n] = n;
    if (!g_wall_screen) {
        g_brick_view = v;
        qsort(order, (size_t)g_wall_box_count, sizeof *order, by_distance);
    }
    for (int n = 0; n < g_wall_box_count; n++) {
        int i = order[n];
        float at[3];
        hk_place(g_wall_box[i].t, g_wall_box[i].centre, at);
        /* A piece waiting overhead for its power play is not in the way yet,
           and one wholly under the road never is. `tall` is half the box's
           height as it lies. */
        const float *r = g_wall_box[i].t, *h = g_wall_box[i].half;
        float tall = fabsf(r[1]) * h[0] + fabsf(r[5]) * h[1] + fabsf(r[9]) * h[2];
        if (at[1] - tall > g_wall_from[1] + 5.0f || at[1] + tall < road_height(at) - 0.3f) continue;
        /* By where the box is, which can be far from the body's origin. */
        float dx = at[0] - g_wall_from[0], dz = at[2] - g_wall_from[2];
        float reach = g_wall_screen ? WALL_RANGE_SCREEN * 1.4f : WALL_RANGE * 1.4f;
        if (!g_wall_box[i].flagged && !(dx * dx + dz * dz < reach * reach && sight_clear(from, at))) continue;
        if (g_wall_screen)
            wall_box(v, g_wall_box[i].t, g_wall_box[i].centre, g_wall_box[i].half, g_wall_box[i].width,
                     g_wall_box[i].colour);
        else
            wall_brick(v, g_wall_box[i].t, g_wall_box[i].centre, g_wall_box[i].half, g_wall_box[i].colour);
    }
}
#endif

static void draw_server_map(const View *v, float ui) {
#ifdef OVERLAY_DEV
    draw_walls(v, ui);
#endif
    static int aligned_nodes;
    unsigned before = g_server_seen;
    mapfeed_copy(&g_server_map, &g_server_seen);
    const ServerMap *m = &g_server_map;
    if (!m->n || !g_track.from_game) return;
    if (before != g_server_seen || aligned_nodes != g_track.n) {
        server_align();
        aligned_nodes = g_track.n;
    }
    float p[3], q[3];
    for (int l = 0; l < m->links; l++) {
        if (m->from[l] >= MAPFEED_NODES || m->to[l] >= MAPFEED_NODES) continue;
        int i = g_server_at[m->from[l]], j = g_server_at[m->to[l]];
        if (!i || !j) continue;
        for (int c = 0; c < 3; c++) {
            p[c] = m->node[i - 1].origin[c] + g_server_off[c];
            q[c] = m->node[j - 1].origin[c] + g_server_off[c];
        }
        world_line(v, p, q, 2.0f * ui, COL(236, 72, 200, 230));
    }
    for (int i = 0; i < m->n; i++) {
        const ServerNode *node = &m->node[i];
        for (int c = 0; c < 3; c++) p[c] = node->a[c] + g_server_off[c], q[c] = node->b[c] + g_server_off[c];
        world_line(v, p, q, 1.0f * ui, COL(236, 72, 200, 110));
        if (node->index >= g_track.n) continue;
        float sum = 0;
        for (int c = 0; c < 3; c++) {
            p[c] = node->origin[c] + g_server_off[c];
            float e = p[c] - g_track.centre[node->index][c];
            sum += e * e;
        }
        if (sum > 25) world_line(v, p, g_track.centre[node->index], 2.0f * ui, COL(248, 60, 60, 255));
    }
    /* The cars the server drives, as it means them: a cyan mast where each
       should be, an arrow the way it heads, a thin line to what it steers
       for. */
    ServerCar car[MAPFEED_CARS];
    int cars = mapfeed_cars(car);
    for (int i = 0; i < cars; i++) {
        float at[3], top[3], nose[3], aim[3];
        for (int c = 0; c < 3; c++) at[c] = car[i].pos[c] + g_server_off[c];
        memcpy(top, at, sizeof top);
        memcpy(nose, at, sizeof nose);
        top[1] += 6.0f;
        nose[0] += 7.0f * sinf(car[i].yaw);
        nose[2] += 7.0f * cosf(car[i].yaw);
        aim[0] = car[i].target[0] + g_server_off[0];
        aim[1] = at[1];
        aim[2] = car[i].target[1] + g_server_off[2];
        nose[1] += 1.0f;
        float low[3] = {at[0], at[1] + 1.0f, at[2]};
        world_line(v, at, top, 3.0f * ui, COL(40, 220, 255, 255));
        world_line(v, low, nose, 5.0f * ui, COL(40, 220, 255, 255));
        world_line(v, low, aim, 1.5f * ui, COL(40, 220, 255, 140));
    }
}


/* A convex polygon, clipped at the near plane, drawn as a fan. */
static void world_poly(const View *v, const float *const *p, int count, DWORD c) {
    float in[8][3], out[12][3];
    int n = 0, far_count = 0;
    for (int i = 0; i < count && i < 8; i++) {
        to_view(v, p[i], in[i]);
        far_count += in[i][2] > v->far_z;
    }
    if (far_count == count) return;
    float nearest = 1e9f;
    for (int i = 0; i < count; i++) {
        const float *a = in[i], *b = in[(i + 1) % count];
        int a_in = a[2] >= NEAR_Z, b_in = b[2] >= NEAR_Z;
        if (a_in) memcpy(out[n++], a, sizeof out[0]);
        if (a_in != b_in) {
            float t = (NEAR_Z - a[2]) / (b[2] - a[2]);
            for (int k = 0; k < 3; k++) out[n][k] = a[k] + (b[k] - a[k]) * t;
            n++;
        }
    }
    if (n < 3) return;
    float xy[12][2];
    for (int i = 0; i < n; i++) {
        if (out[i][2] < nearest) nearest = out[i][2];
        to_screen(v, out[i], xy[i]);
    }
    c = fade(v, c, nearest);
    for (int i = 1; i + 1 < n; i++)
        tri(g_world_layer, xy[0][0], xy[0][1], xy[i][0], xy[i][1], xy[i + 1][0], xy[i + 1][1], c);
}

static void world_quad(const View *v, const float *p0, const float *p1, const float *p2,
                       const float *p3, DWORD c) {
    const float *p[4] = {p0, p1, p2, p3};
    world_poly(v, p, 4, c);
}

/* The game camera's own projection, into a w x h rectangle at (x, y).  Its
   angle 1 (+0x470) is the vertical field of view. */
static void camera_view(View *v, float cam[4][4], float x, float y, float w, float h) {
    for (int k = 0; k < 3; k++) {
        v->eye[k] = cam[0][k];
        v->right[k] = -cam[1][k];
        v->up[k] = cam[2][k];
        v->dir[k] = cam[3][k];
    }
    float a1 = g_cam_angles[0];
    if (!(a1 > 0.1f && a1 < 3.0f)) a1 = 1.221f;
    v->f = h * 0.5f / tanf(a1 * 0.5f);
    v->cx = x + w * 0.5f;
    v->cy = y + h * 0.5f;
    v->far_z = 1000.0f;
    v->map = 0;
}

/* ---- Overlay state ----------------------------------------------------- */

/* g_visible: the HUD (F8; `hud = 0` in overlay.ini starts it hidden). g_debug: the full-screen projection, the AI line,
   other cars, your trail and the input readouts (F10). */
static int g_visible = 1, g_debug = 0;
/* Speed in mph instead of km/h (F7; kept in overlay.ini as units = mph). */
static int g_mph;
/* Auto-drive (F11; kept in overlay.ini as autodrive = 1): the game's own AI
   drives the local human slot. See "Auto-drive" before overlay() below. */
static volatile LONG g_autodrive;
/* Transient banner for auto-drive changes. Toggle on/off notices go
   through the game's own banner (Hud::cMessageElement entries, the
   place/powerplay messages) when the HUD chain checks out - see
   ad_notice_native below; the custom draw here is the fallback and
   still carries the locked/unavailable warnings. */
static DWORD g_ad_notice_until;
static char g_ad_notice[48];
static DWORD g_ad_anim_t0; /* tick the map ring last started sweeping in */
static DWORD g_ad_ring_off_t0; /* tick the ring started sweeping back out (0 = none) */
static DWORD g_ad_ring_col;    /* ring colour while reversing (what it was when it dropped) */
static int g_ad_was_showing, g_ad_was_ai;
static volatile LONG g_ad_your_player; /* your player record, published by build() */
static volatile LONG g_ad_game_driving; /* the selector hook's last entry flags for
                                           your slot had AI/Tracktivity set: the
                                           manager (the game) put it there */
static volatile LONG g_ad_online_remote; /* build(): a remote (bit 4) player car
                                            is in this race */
static void ad_notice(const char *text_) {
    strncpy(g_ad_notice, text_, sizeof g_ad_notice - 1);
    g_ad_notice[sizeof g_ad_notice - 1] = 0;
    g_ad_notice_until = GetTickCount() + 2600;
}

/* Dispatch a toggle notice through the game's own HUD banner: call
   show-message (0x5619E0, __fastcall, HUD object in ecx) directly -
   calling it is not patching it, so nothing here can trip the pool
   reaction the old route hook did (checked live 2026-12-14: calling it
   repeatedly sprouts no worker pairs, gate stays 257). The HUD object
   is the dispatcher's field at +0x28C, and the dispatcher is the
   singleton at [0xD7491C] (its ctor stores it there at 0x55B4AC).
   Entry id 200 is ours (the game's message ids are < 160); a3/a4 are
   0. Checked live 2026-12-14: chain reads HUD count 16 with entries
   in place during a race. Falls back to the custom banner off-races
   or if the chain / show-message prologue does not check out.

   The danger variant (0x561DB0) is the game's own preempting notice:
   it clears every queued entry (set-id 0 through the size at +0x10),
   sets the object's +0x2C/+0x2E bytes, then delegates to 0x5619E0.
   The game uses it for TEXT_DANGER, TEXT_ELIMINATED and the critical
   helicopter damage. Steering back in is the one abrupt, must-not-miss
   change, so it reuses that variant; deliberate F11 toggles stay on
   the plain queue. */
typedef void (__fastcall *AdShowMsgFn)(void *hud, void *unused, const char *text, int id,
                                      int a3, int a4, float dur);
/* kind1: the dispatcher's second message object at +0x290 (2 big
   entries; the +0x28C object has 16). Measured live in an elimination
   (2026-12-14): the danger banner is kind0 + danger fn + a3=0 + a4=2
   (ids 86/87/90 all a4=2); a4=0 on the same path renders plain cyan. */
static int ad_notice_native2(const char *text_, int kind1, int danger, int a3, int a4, int id) {
    static const BYTE want[5] = {0x8B, 0x44, 0x24, 0x04, 0x56}; /* mov eax,[esp+4]; push esi */
    static const BYTE want_danger[4] = {0x56, 0x57, 0x8B, 0xF1}; /* push esi; push edi; mov esi,ecx */
    BYTE got[5] = {0};
    DWORD disp = 0, hud = 0, arr = 0, count = 0, size = 0;
    DWORD slots = kind1 ? 2 : 16;
    DWORD fn = danger ? 0x561DB0u : 0x5619E0u;
    if (!race_active_now() || !peek(0xD7491C, &disp, 4) || !disp ||
        !peek(disp + (kind1 ? 0x290 : 0x28C), &hud, 4) || !hud || !peek(hud + 0x14, &arr, 4) || !arr ||
        !peek(hud + 0x1C, &count, 4) || count != slots ||
        (danger && (!peek(hud + 0x10, &size, 4) || size != slots)) ||
        !peek(fn, got, danger ? 4 : 5) || memcmp(got, danger ? want_danger : want, danger ? 4 : 5))
        return 0;
    __try {
        ((AdShowMsgFn)(void *)(UINT_PTR)fn)((void *)(UINT_PTR)hud, NULL, text_, id, a3, a4, 2.6f);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
    say("auto-drive: native notice dispatched%s%s", danger ? " (danger)" : "", kind1 ? " (kind1)" : "");
    return 1;
}

static int ad_notice_native(const char *text_, int danger) {
    return ad_notice_native2(text_, 0, danger, 0, 0, 200);
}

static void ad_notice_toggle(const char *text_) {
    if (!ad_notice_native(text_, 0)) ad_notice(text_);
}

static void ad_notice_danger(const char *text_) {
    /* The game's danger shape, measured live in an elimination
       (2026-12-14): kind0 object, danger fn, a3=0, a4=2 - the a4 is
       what renders the orange/red alert banner (a4=0 renders plain
       cyan, checked live). */
    if (!ad_notice_native2(text_, 0, 1, 0, 2, 200)) ad_notice(text_);
}

/* Released builds (no OVERLAY_DEV: dinput8.dll and the .asi) never let
   auto-drive engage in an online race. Online is the race object's type
   at [0xD6EE78] being 6 or 7 (the networked setup paths at 0x517F6E and
   0x4536FC branch on exactly those; checked live 2026-12-13: offline
   Quick Race reads 3, the menu 9) or any remote player car being in the
   race (a guest sees the others remote; the host's type still says 6/7).
   Dev builds are exempt, so the gate can be tested against a lobby;
   the game's own scripted drive (g_ad_game_driving) is not ours and is
   shown either way. */
#define AD_RACE_TYPE 0x00D6EE78u
static int ad_online_blocked(void) {
#ifdef OVERLAY_DEV
    return 0;
#else
    DWORD type = word(AD_RACE_TYPE);
    return type == 6 || type == 7 || g_ad_online_remote;
#endif
}
/* Auto-drive the user asked for (F11) and may actually engage here. */
static int ad_user_driving(void) { return g_autodrive && !ad_online_blocked(); }

/* The player steering on the keyboard: auto-drive hands back at once (the
   F11 toggle off, with a banner). Pad steering is not polled here: calling
   XInputGetState through the export boot.c patches recursed through the
   hooks and overflowed the stack on enabling (0xC00000FD, 2026-12-13). */
static int ad_steering_input(void) {
    return (GetAsyncKeyState(VK_LEFT) & 0x8000) || (GetAsyncKeyState(VK_RIGHT) & 0x8000) ||
           (GetAsyncKeyState('A') & 0x8000) || (GetAsyncKeyState('D') & 0x8000);
}
static float g_lead = 0.033f; /* seconds; see read_settings */

#define TRAIL 1500
static struct {
    float pos[3];
    int drifting;
} g_trail[TRAIL];
static int g_trail_head, g_trail_count;

#define HISTORY 200 /* 10 s at 20 Hz */
static struct {
    float kmh;
    int drifting;
} g_history[HISTORY];
static int g_history_head, g_history_count;
static ULONGLONG g_history_time;

static void remember(const Car *you) {
    if (g_trail_count) {
        float *last = g_trail[(g_trail_head + TRAIL - 1) % TRAIL].pos;
        float d[3] = {you->pos[0] - last[0], you->pos[1] - last[1], you->pos[2] - last[2]};
        float gap = len3(d);
        if (gap > 60.0f) g_trail_count = 0; /* respawn or new race */
        else if (gap < 1.5f) goto history;
    }
    memcpy(g_trail[g_trail_head].pos, you->pos, sizeof you->pos);
    g_trail[g_trail_head].drifting = you->drifting;
    g_trail_head = (g_trail_head + 1) % TRAIL;
    if (g_trail_count < TRAIL) g_trail_count++;
history: {
    ULONGLONG now = GetTickCount64();
    if (now - g_history_time < 50) return;
    g_history_time = now;
    g_history[g_history_head].kmh = len3(you->vel) * 3.6f;
    g_history[g_history_head].drifting = you->drifting;
    g_history_head = (g_history_head + 1) % HISTORY;
    if (g_history_count < HISTORY) g_history_count++;
}
}

static float drift_angle(const Car *c) { /* degrees, positive: nose right of travel */
    if (len3(c->vel) < 3.0f) return 0.0f;
    return atan2f(dot3(c->vel, c->rot[0]), dot3(c->vel, c->rot[2])) * 57.29578f;
}

/* ---- Building the frame ------------------------------------------------ */

static void draw_world(const View *v, float ui, const Car *cars, int count, const Car *you);
static void label(float x, float y, float ui, DWORD c, const char *s);

/* Corner i of a car's box: bit 0 picks x (along row 0, left), bit 1 y (up),
   bit 2 z (along row 2, the nose); 0 the minimum, 1 the maximum. */
static void box_corner(const Car *c, int i, float *o) {
    float x = i & 1 ? c->box_max[0] : c->box_min[0];
    float y = i & 2 ? c->box_max[1] : c->box_min[1];
    float z = i & 4 ? c->box_max[2] : c->box_min[2];
    for (int k = 0; k < 3; k++) o[k] = c->pos[k] + c->rot[0][k] * x + c->rot[1][k] * y + c->rot[2][k] * z;
}

static void world_box(const View *v, const Car *c, float width, DWORD colour, DWORD nose) {
    float p[8][3];
    for (int i = 0; i < 8; i++) box_corner(c, i, p[i]);
    for (int i = 0; i < 8; i++)
        for (int bit = 1; bit < 8; bit <<= 1)
            if (!(i & bit)) /* front edges (z max on both ends) in the nose colour */
                world_line(v, p[i], p[i | bit], width, (i & 4) && bit != 4 ? nose : colour);
}

/* The road's surface and edges, each link along its curve when it has one.
   outline: edges first, then an opaque surface over them, so where links
   overlap (junctions, node chains side by side) the edges inside the road
   are covered and only its outline shows; give twice the visible width. */
static const Road *g_sort_road;
static int by_height(const void *a, const void *b) {
    const Road *r = g_sort_road;
    int i = *(const int *)a, j = *(const int *)b;
    float x = r->centre[r->a[i]][1] + r->centre[r->b[i]][1], y = r->centre[r->a[j]][1] + r->centre[r->b[j]][1];
    return x < y ? -1 : x > y ? 1 : i - j;
}

#ifdef OVERLAY_DEV
/* The map's road, widened or narrowed to the first wall on each side of the
   AI's line. Looked for this far above the road, so kerbs and bumps pass
   under; only upright faces count. Never narrower than the AI's width, which
   is known drivable, and that where no wall is within reach. One ray slips
   between posts and the next clips one, so each edge is the middle value of
   the points around it, then averaged. Worked out once for a track and its
   walls. */
#define EDGE_HEIGHT 0.4f
#define EDGE_REACH 30.0f
#define EDGE_WINDOW 5 /* points each side */
static float g_wide[2][MAX_CURVE_POINTS][3];
static int g_wide_of[3];

static void widen_road(void) {
    if (g_wide_of[0] == g_grid_of && g_wide_of[1] == g_track.n && g_wide_of[2] == g_track.links) return;
    g_wide_of[0] = g_grid_of, g_wide_of[1] = g_track.n, g_wide_of[2] = g_track.links;
    static float reach[2][MAX_CURVE_POINTS], middle[2][MAX_CURVE_POINTS], half[2][MAX_CURVE_POINTS];
    int rays = 0, met = 0, wider = 0, points = 0;
    float gained = 0;
    for (int l = 0; l < g_track.links; l++)
        for (int side = 0; side < 2; side++) {
            float(*edge)[3] = side ? g_tc_right : g_tc_left;
            for (int k = g_tc_start[l]; k < g_tc_start[l] + g_tc_count[l]; k++) {
                float c[3], d[3], end[3];
                for (int a = 0; a < 3; a++) c[a] = 0.5f * (g_tc_left[k][a] + g_tc_right[k][a]);
                float x = edge[k][0] - c[0], z = edge[k][2] - c[2], length = sqrtf(x * x + z * z);
                half[side][k] = reach[side][k] = length;
                if (length < 0.1f) continue;
                d[0] = c[0], d[1] = c[1] + EDGE_HEIGHT, d[2] = c[2];
                end[0] = c[0] + x / length * EDGE_REACH, end[1] = d[1], end[2] = c[2] + z / length * EDGE_REACH;
                float hit = sight_first(d, end, 1);
                rays++;
                if (hit < 1.0f) reach[side][k] = fmaxf(length, hit * EDGE_REACH), met++;
            }
        }
    /* The middle value first (into `middle`), then the average of those. */
    static int before[MAX_NODES], after[MAX_NODES];
    for (int n = 0; n < MAX_NODES; n++) before[n] = after[n] = -1;
    for (int l = 0; l < g_track.links; l++)
        if (g_tc_count[l] >= 2) before[g_track.b[l]] = after[g_track.a[l]] = l;
    for (int pass = 0; pass < 2; pass++)
        for (int l = 0; l < g_track.links; l++) {
            int s0 = g_tc_start[l], n = g_tc_count[l];
            int prev = before[g_track.a[l]], next = after[g_track.b[l]];
            for (int side = 0; side < 2; side++)
                for (int k = 0; k < n; k++) {
                    const float *from = pass ? middle[side] : reach[side];
                    float near_by[2 * EDGE_WINDOW + 1];
                    int count = 0;
                    for (int o = -EDGE_WINDOW; o <= EDGE_WINDOW; o++) {
                        /* past an end, into the joined link (its shared point is skipped) */
                        int j = k + o, at = -1;
                        if (j >= 0 && j < n)
                            at = s0 + j;
                        else if (j < 0 && prev >= 0 && g_tc_count[prev] - 1 + j >= 0)
                            at = g_tc_start[prev] + g_tc_count[prev] - 1 + j;
                        else if (j >= n && next >= 0 && j - n + 1 < g_tc_count[next])
                            at = g_tc_start[next] + j - n + 1;
                        if (at < 0) continue;
                        float value = from[at];
                        int i = count++;
                        for (; i > 0 && near_by[i - 1] > value; i--) near_by[i] = near_by[i - 1];
                        near_by[i] = value;
                    }
                    if (!pass) {
                        middle[side][s0 + k] = near_by[count / 2];
                        continue;
                    }
                    float sum = 0;
                    for (int i = 0; i < count; i++) sum += near_by[i];
                    float(*edge)[3] = side ? g_tc_right : g_tc_left;
                    float(*wide)[3] = g_wide[side];
                    int at = s0 + k;
                    float length = half[side][at], open = fmaxf(length, sum / (float)count);
                    memcpy(wide[at], edge[at], 12);
                    if (length < 0.1f) continue;
                    float cx = 0.5f * (g_tc_left[at][0] + g_tc_right[at][0]);
                    float cz = 0.5f * (g_tc_left[at][2] + g_tc_right[at][2]);
                    wide[at][0] = cx + (edge[at][0] - cx) / length * open;
                    wide[at][2] = cz + (edge[at][2] - cz) / length * open;
                    points++;
                    wider += open > length + 1.0f;
                    gained += open - length;
                }
        }
    /* Segments meeting at a node have their own edge points there: join them
       in the middle, easing over the next few points so no step is left. */
    static float join[2][MAX_NODES][2];
    static int joined[2][MAX_NODES];
    memset(join, 0, sizeof join);
    memset(joined, 0, sizeof joined);
    for (int pass = 0; pass < 2; pass++)
        for (int l = 0; l < g_track.links; l++) {
            int s0 = g_tc_start[l], n = g_tc_count[l];
            if (n < 2) continue;
            for (int side = 0; side < 2; side++)
                for (int end = 0; end < 2; end++) {
                    int node = end ? g_track.b[l] : g_track.a[l], at = end ? s0 + n - 1 : s0;
                    if (!pass) {
                        join[side][node][0] += g_wide[side][at][0];
                        join[side][node][1] += g_wide[side][at][2];
                        joined[side][node]++;
                        continue;
                    }
                    float dx = join[side][node][0] / (float)joined[side][node] - g_wide[side][at][0];
                    float dz = join[side][node][1] / (float)joined[side][node] - g_wide[side][at][2];
                    int ease = n / 2 < 4 ? n / 2 : 4;
                    if (ease < 1) ease = 1;
                    for (int j = 0; j < ease; j++) {
                        float share = 1.0f - (float)j / (float)ease;
                        float *p = g_wide[side][end ? at - j : at + j];
                        p[0] += dx * share;
                        p[2] += dz * share;
                    }
                }
        }
    say("road edges: %d triangles of %d meshes; %d of %d rays met a wall; %d of %d edge points over 1 m wider than "
        "the AI's, by %.1f m on average over all",
        g_tri_count, g_wall_meshes, met, rays, wider, points, (double)(gained / (float)(points ? points : 1)));
}
#endif

static void draw_road(const View *v, DWORD fill, DWORD edge, float width, int outline) {
    /* The file's roads only where they are this track's graph;
       elsewhere (a track with no reconstruction yet) the game's
       own graph. Before the game graph is read, the file stands in. */
    const Road *road = &g_track;
    if (g_track.from_game) {
        if (g_roads_on_track && g_roads.links) road = &g_roads;
    } else if (g_roads.links) road = &g_roads;
    else if (g_model.links) road = &g_model;
    /* the curves: SST4's for the road graph, track_curves' for the game's */
    float(*cl)[3] = road == &g_roads ? g_curve_left : road == &g_track ? g_tc_left : NULL;
    float(*cr)[3] = road == &g_roads ? g_curve_right : g_tc_right;
    const int *cs = road == &g_roads ? g_curve_start : g_tc_start, *cc = road == &g_roads ? g_curve_count : g_tc_count;
#ifdef OVERLAY_DEV
    if (v->map && road == &g_track && g_track.from_game && g_cell_start) {
        widen_road();
        cl = g_wide[0];
        cr = g_wide[1];
    }
#endif
    /* Higher road is painted over lower, as seen from above. */
    static int order[MAX_NODES];
    for (int l = 0; l < road->links; l++) order[l] = l;
    g_sort_road = road;
    qsort(order, (size_t)road->links, sizeof *order, by_height);
    /* Sections of the game's track that were open in this race and closed
       again (a shortcut) in borderless grey first, the open road over them. */
    for (int step = 0; step < 4; step++) {
        int open = step >= 2, pass = outline ? 1 - (step & 1) : (step & 1);
        if (outline && !open && pass == 1) continue; /* dead sections: grey surface only, no border (as the open road) */
        DWORD f = open ? fill : (fill & 0xFF000000u) | 0x00262A32u;
        DWORD e = open ? edge : COL(95, 104, 118, 110);
        int from = g_layers[g_world_layer].n;
        if (outline && pass == 0) { /* the surface replaces what is under it: premultiply */
            DWORD a = f >> 24;
            f = (a << 24) | (((f >> 16 & 255) * a / 255) << 16) | (((f >> 8 & 255) * a / 255) << 8) |
                ((f & 255) * a / 255);
        }
        for (int n = 0; n < road->links; n++) {
            int l = order[n];
            if (link_shown(road, l) != open || (!open && (road != &g_track || !g_track_was_open[l]))) continue;
            int i = road->a[l], j = road->b[l];
            if (cl && cc[l] >= 2) {
                const int s0 = cs[l];
                for (int k = s0; k + 1 < s0 + cc[l]; k++) {
                    if (pass == 0)
                        world_quad(v, cl[k], cl[k + 1], cr[k + 1], cr[k], f);
                    else {
                        world_line(v, cl[k], cl[k + 1], width, e);
                        world_line(v, cr[k], cr[k + 1], width, e);
                    }
                }
            } else if (pass == 0) {
                world_quad(v, road->left[i], road->left[j], road->right[j], road->right[i], f);
            } else {
                world_line(v, road->left[i], road->left[j], width, e);
                world_line(v, road->right[i], road->right[j], width, e);
            }
        }
        if (outline && pass == 0 && g_world_layer == L_MAP && g_replace_count < MAX_REPLACE &&
            g_layers[L_MAP].n > from) {
            g_replace_from[g_replace_count] = from;
            g_replace_to[g_replace_count++] = g_layers[L_MAP].n;
        }
    }
}

/* ---- Map: a zoomed-out chase view of the road around you --------------- */

/* Map zoom is automatic, by speed: near at a standstill (60 m of road
   in view), far at speed (600 m at 200 mph), easing between so it never
   jumps. Reseeded whenever no race is live (build()). */
static float g_map_span;
static float g_map_heading[2];
static int g_map_heading_ok;

static void build_map(float px, float py, float pw, float ph, float ui, const Car *cars, int count,
                      const Car *you, float (*cam)[4]) {
    /* No panel: just the road, floating over the game, faded at its sides
       (draw_map_offscreen) */
    g_map_rect.left = (LONG)px;
    g_map_rect.top = (LONG)py;
    g_map_rect.right = (LONG)(px + pw);
    g_map_rect.bottom = (LONG)(py + ph);
    if (!you) return;

    /* Heading: the game camera's, flattened, so the map turns with it, also
       when looking left, right or back. Without a camera, the car's nose,
       smoothed so the view swings rather than snaps. */
    float cx = cam ? cam[3][0] : 0, cz = cam ? cam[3][2] : 0, cl = sqrtf(cx * cx + cz * cz);
    float lx = cam ? cam[1][0] : 0, lz = cam ? cam[1][2] : 0, ll = sqrtf(lx * lx + lz * lz);
    float nx = you->rot[2][0], nz = you->rot[2][2], nl = sqrtf(nx * nx + nz * nz);
    if (cl > 1e-3f && ll > 1e-3f) {
        nx = cx, nz = cz, nl = cl;
        g_map_heading_ok = 0; /* follow the camera exactly */
    }
    if (nl < 1e-3f) return;
    nx /= nl, nz /= nl;
    if (!g_map_heading_ok) {
        g_map_heading[0] = nx, g_map_heading[1] = nz;
        g_map_heading_ok = 1;
    } else {
        g_map_heading[0] += (nx - g_map_heading[0]) * 0.06f;
        g_map_heading[1] += (nz - g_map_heading[1]) * 0.06f;
        float l = sqrtf(g_map_heading[0] * g_map_heading[0] + g_map_heading[1] * g_map_heading[1]);
        if (l < 1e-3f) g_map_heading[0] = nx, g_map_heading[1] = nz, l = 1;
        g_map_heading[0] /= l, g_map_heading[1] /= l;
    }
    float h[3] = {g_map_heading[0], 0, g_map_heading[1]};
    /* left of the heading: the side the camera's left (row 1) is on, else
       the car's own left (row 0) */
    float left[3] = {h[2], 0, -h[0]};
    float sx = ll > 1e-3f ? lx : you->rot[0][0], sz = ll > 1e-3f ? lz : you->rot[0][2];
    if (left[0] * sx + left[2] * sz < 0) left[0] = -left[0], left[2] = -left[2];

    float frac = you->mph <= 0.0f ? 0.0f : you->mph >= 200.0f ? 1.0f : you->mph / 200.0f;
    float span_target = 60.0f + 540.0f * frac; /* metres of road in view */
    if (!g_map_span) g_map_span = span_target;
    g_map_span += (span_target - g_map_span) * 0.05f;
    float span = g_map_span, back = span * 0.55f, height = span * 0.42f;
    View v;
    float target[3];
    for (int k = 0; k < 3; k++) {
        v.eye[k] = you->pos[k] - h[k] * back;
        target[k] = you->pos[k]; /* centred on the car marker (server mods copy) */
    }
    v.eye[1] += height;
    float d[3] = {target[0] - v.eye[0], target[1] - v.eye[1], target[2] - v.eye[2]}, dl = len3(d);
    for (int k = 0; k < 3; k++) v.dir[k] = d[k] / dl, v.right[k] = -left[k];
    float up[3] = {-v.dir[0] * v.dir[1], 1 - v.dir[1] * v.dir[1], -v.dir[2] * v.dir[1]}, ul = len3(up);
    for (int k = 0; k < 3; k++) v.up[k] = up[k] / ul;
    v.f = ph * 0.5f / tanf(0.42f);
    v.cx = px + pw * 0.5f;
    v.cy = py + ph * 0.5f;
    v.far_z = span * 4.0f;
    v.map = 1;
    g_world_layer = L_MAP;

    /* Who is driving sets the road's colour, always with no edge lines
       (Forza's route look): your auto-drive pale cyan, lighter than its
       ring; the game's own AI takeover grey; manual white-grey. */
    if (ad_user_driving())
        draw_road(&v, COL(168, 240, 255, 225), COL(168, 240, 255, 0), 3 * ui, 1);
    else if (g_ad_game_driving)
        draw_road(&v, COL(158, 168, 182, 225), COL(158, 168, 182, 0), 3 * ui, 1);
    else
        draw_road(&v, COL(226, 232, 240, 190), COL(226, 232, 240, 0), 3 * ui, 1);

    if (g_debug) {
        /* The AI's line through the drivable sections */
        if (g_track.from_game)
            for (int l = 0; l < g_track.links; l++)
                if (g_track.drivable[l])
                    world_line(&v, g_track.centre[g_track.a[l]], g_track.centre[g_track.b[l]], 1.5f * ui,
                               COL(255, 255, 255, 140));
        /* Your trail, orange where the game flagged a drift */
        for (int i = 1; i < g_trail_count; i++) {
            int a = (g_trail_head + TRAIL - g_trail_count + i - 1) % TRAIL, b = (a + 1) % TRAIL;
            world_line(&v, g_trail[a].pos, g_trail[b].pos, 2.5f * ui,
                       g_trail[b].drifting ? COL(251, 146, 60, 255) : COL(226, 232, 240, 180));
        }
    }

#ifdef OVERLAY_DEV
    memcpy(g_wall_from, you->pos, sizeof g_wall_from);
    g_wall_screen = 0;
#endif
    draw_server_map(&v, ui);

    /* Other cars: grey AI, pink players; names only in debug */
    g_label_bounds = g_map_rect;
    for (int i = 0; i < count; i++) {
        const Car *c = &cars[i];
        if (c == you) continue;
        float o[3], s2[2];
        to_view(&v, c->pos, o);
        if (o[2] < NEAR_Z || o[2] > v.far_z) continue;
        to_screen(&v, o, s2);
        DWORD colour = car_colour(c);
        float r = 7 * ui;
        car_marker(L_MAP, s2[0], s2[1], r, 1.5f * ui, c, c->slot);
        if (g_debug && c->name[0]) label(s2[0], s2[1] - r - 20 * ui, ui, colour, c->name);
    }

    /* You: a chevron on the road, pointing along your nose, its wings along
       the car's own left (row 0), not the map's: looking sideways, the map's
       left runs along the nose */
    float L = span * 0.035f, tip[3], bl[3], br[3], notch[3];
    if (L < 3) L = 3;
    for (int k = 0; k < 3; k++) {
        float nose = you->rot[2][k], side = you->rot[0][k];
        tip[k] = you->pos[k] + nose * L;
        bl[k] = you->pos[k] - nose * L * 0.7f + side * L * 0.75f;
        br[k] = you->pos[k] - nose * L * 0.7f - side * L * 0.75f;
        notch[k] = you->pos[k] - nose * L * 0.3f;
    }
    /* The same black rim as the other cars' markers. */
    float Lo = L * 1.35f, otip[3], obl[3], obr[3], onotch[3];
    for (int k = 0; k < 3; k++) {
        float nose = you->rot[2][k], side = you->rot[0][k];
        otip[k] = you->pos[k] + nose * Lo;
        obl[k] = you->pos[k] - nose * Lo * 0.7f + side * Lo * 0.75f;
        obr[k] = you->pos[k] - nose * Lo * 0.7f - side * Lo * 0.75f;
        onotch[k] = you->pos[k] - nose * Lo * 0.3f;
    }
    DWORD me = faded(C_WHITE, you->slot);
    const float *o1[3] = {otip, obl, onotch}, *o2[3] = {otip, onotch, obr};
    world_poly(&v, o1, 3, C_EDGE);
    world_poly(&v, o2, 3, C_EDGE);
    const float *t1[3] = {tip, bl, notch}, *t2[3] = {tip, notch, br};
    world_poly(&v, t1, 3, me);
    world_poly(&v, t2, 3, me);

}

/* Text is not clipped by the scissor, so labels outside the view are skipped. */
static void label(float x, float y, float ui, DWORD c, const char *s) {
    float size = 20 * ui, w = text_width(size, s);
    x -= w * 0.5f;
    if (x < g_label_bounds.left || x + w > g_label_bounds.right || y < g_label_bounds.top ||
        y + size > g_label_bounds.bottom)
        return;
    rect(L_FG, x - 4 * ui, y, w + 8 * ui, size, COL(6, 14, 26, 140));
    text(x, y, size, c, s);
}

static void draw_world(const View *pv, float ui, const Car *cars, int count, const Car *you) {
    const View v = *pv;
#ifndef OVERLAY_DEV /* dev builds show the real walls; the AI's road confuses them */
    /* Track ribbon */
    draw_road(&v, COL(75, 85, 99, 45), COL(34, 211, 238, 220), 3 * ui, 0);
    /* The reconstructed tiles joined along the game's open links */
    if (g_track.from_game)
        for (int l = 0; l < g_track.links; l++) {
            int i = g_track.a[l], j = g_track.b[l];
            if (g_track.drivable[l] && g_tile_ok[i] && g_tile_ok[j])
                world_line(&v, g_tile[i], g_tile[j], 2.5f * ui, COL(47, 211, 245, 140));
        }
    /* The AI's line through the drivable sections */
    if (g_track.from_game)
        for (int l = 0; l < g_track.links; l++)
            if (g_track.drivable[l])
                world_line(&v, g_track.centre[g_track.a[l]], g_track.centre[g_track.b[l]], 1.5f * ui, COL(255, 255, 255, 130));
#endif

    /* Your trail, orange where the game flagged a drift */
    for (int i = 1; i < g_trail_count; i++) {
        int a = (g_trail_head + TRAIL - g_trail_count + i - 1) % TRAIL, b = (a + 1) % TRAIL;
        DWORD c = g_trail[b].drifting ? COL(251, 146, 60, 255) : COL(226, 232, 240, 160);
        world_line(&v, g_trail[a].pos, g_trail[b].pos, 2.5f * ui, c);
    }

    /* Other cars */
    for (int i = 0; i < count; i++) {
        const Car *c = &cars[i];
        if (c == you) continue;
        float o[3], s[2];
        to_view(&v, c->pos, o);
        if (o[2] < NEAR_Z || o[2] > v.far_z) continue;
        to_screen(&v, o, s);
        DWORD colour = car_colour(c);
        float r = 6 * ui;
        if (c->has_box) {
            world_box(&v, c, 4 * ui, C_EDGE, C_EDGE);
            world_box(&v, c, 2 * ui, colour, COL(34, 197, 94, 255));
            float top[3] = {c->pos[0] + c->rot[1][0] * c->box_max[1], c->pos[1] + c->rot[1][1] * c->box_max[1],
                            c->pos[2] + c->rot[1][2] * c->box_max[1]};
            to_view(&v, top, o);
            if (o[2] > NEAR_Z) to_screen(&v, o, s);
        } else {
            float e = 1.5f * ui, rim[8] = {s[0], s[1] - r - e, s[0] + r + e, s[1],
                                            s[0], s[1] + r + e, s[0] - r - e, s[1]};
            quad(g_world_layer, rim, faded(C_EDGE, c->slot));
            float xy[8] = {s[0], s[1] - r, s[0] + r, s[1], s[0], s[1] + r, s[0] - r, s[1]};
            quad(g_world_layer, xy, colour);
        }
        if (c->name[0]) label(s[0], s[1] - r - 20 * ui, ui, colour, c->name);
    }

    /* You: your car's box */
    if (you->has_box) {
        world_box(&v, you, 4 * ui, C_EDGE, C_EDGE);
        world_box(&v, you, 2 * ui, COL(255, 255, 255, 230), COL(34, 197, 94, 255));
    }
    float o[3], s[2];
    to_view(&v, you->pos, o);
    if (o[2] > NEAR_Z) {
        to_screen(&v, o, s);
        label(s[0], s[1] + 10 * ui, ui, COL(255, 255, 255, 255), you->name);
    }
}

static const char *ordinal_suffix(int n) {
    return n % 10 == 1 && n % 100 != 11 ? "ST" : n % 10 == 2 && n % 100 != 12 ? "ND"
         : n % 10 == 3 && n % 100 != 13 ? "RD" : "TH";
}

static const char *ordinal(int n) {
    static char buf[8];
    const char *suffix = n % 10 == 1 && n % 100 != 11 ? "ST" : n % 10 == 2 && n % 100 != 12 ? "ND"
                       : n % 10 == 3 && n % 100 != 13 ? "RD" : "TH";
    snprintf(buf, sizeof buf, "%d%s", n, suffix);
    return buf;
}

/* Top left: lap, race time, live standings and a progress bar. */
/* Returns the y under the panel (py when nothing is drawn). */
static float build_standings(float px, float py, float ui, const Car *cars, int count,
                             const Car *you) {
    Progress progress[16];
    int n = read_progress(progress, 16);
    if (n == 0 || !you) return py;
    /* The race's lap count, for the header before your own progress arrives. */
    int total_laps = 0;
    for (int i = 0; i < n; i++)
        if (progress[i].laps >= 0 && progress[i].total_laps > 0 && progress[i].total_laps < 100)
            total_laps = progress[i].total_laps;
    int order[16], m = 0;
    float total[16];
    for (int i = 0; i < n; i++) {
        if (progress[i].laps < 0 || progress[i].lap_length <= 0) continue;
        /* cTrackLogicOutput's distance is already cumulative over the race
           (live 2026-12-14: lap 20, distance 29187, lap_length 1459.28;
           the lap-progress bar below reads it with fmod). Adding the laps
           again doubled every total, so a lead grew by 2 laps per crossing. */
        total[i] = progress[i].distance;
        order[m++] = i;
    }
    /* Even with no progress yet, the header shows its resting values
       (LAP 1, 0:00.00) instead of appearing a moment after the panel. */
    for (int a = 1; a < m; a++) /* insertion sort, furthest first */
        for (int b = a; b > 0 && total[order[b]] > total[order[b - 1]]; b--) {
            int t = order[b];
            order[b] = order[b - 1];
            order[b - 1] = t;
        }

    float pw = 400 * ui, line_h = 28 * ui, pad = 12 * ui;
    float ph = pad * 2 + 46 * ui + 30 * ui + m * line_h;
    panel(px, py, pw, ph, ui);
    const Progress *mine = you->slot < n ? &progress[you->slot] : NULL;
    if (mine && mine->power_level >= 0) {
        static int last_power_level = -1;
        if (mine->power_level != last_power_level) {
            say("power level %d (amount %.1f)", mine->power_level, (double)mine->power);
            last_power_level = mine->power_level;
        }
    }
    char buf[96];
    float x = px + pad, y = py + pad;
    {
        int have = mine && mine->laps >= 0;
        int lap = have ? mine->laps + 1 : 1;
        int laps_total = 0;
        /* A sane own total is the lap limit. Only when the slot has none
           at all (0) fall back to the race's, for the sentinel slots.
           A garbage own total (the tutorial reads 2048) must not use the
           race fallback: that is a drone's 1, and clamping to it froze
           the display at LAP 1 while laps kept counting. */
        if (have) {
            /* The local car's own total can be a plausible wrong number (7
               in a 3-lap hosted race, 2026-12-22): the others outvote it. */
            int common = common_total_laps(progress, n);
            static int logged_own = -1, logged_common = -1;
            if (mine->own_total != logged_own || common != logged_common) {
                say("lap total: own %d, most cars %d (of %d)", mine->own_total, common, n);
                logged_own = mine->own_total;
                logged_common = common;
            }
            if (mine->own_total > 0 && mine->own_total < 100)
                laps_total = common > 0 ? common : mine->own_total;
            else if (mine->own_total <= 0 && total_laps > 0 && total_laps < 100) laps_total = total_laps;
            if (laps_total > 0 && lap > laps_total) lap = laps_total;
        }
        /* Like the game's own place and lap HUD: white words, red number. */
        float after = text(x, y, 40 * ui, C_WHITE, "LAP ");
        snprintf(buf, sizeof buf, "%d", lap);
        after = text(after, y, 40 * ui, C_RED, buf);
        if (laps_total > 0) {
            snprintf(buf, sizeof buf, "/%d", laps_total);
            text(after, y, 40 * ui, C_WHITE, buf);
        }
        int t = have && isfinite(mine->time) && mine->time > 0 ? (int)(mine->time * 100.0f) : 0;
        snprintf(buf, sizeof buf, "%d:%02d.%02d", t / 6000, t / 100 % 60, t % 100);
        fixed_text(px + pw - pad - fixed_width(30 * ui, buf), y + 8 * ui, 30 * ui, C_WHITE, buf);
    }
    y += 48 * ui;

    /* Progress along the lap: every car on one bar, you on top. */
    float bx = x, bw = pw - 2 * pad, by = y + 8 * ui;
    rect(L_FG, bx, by, bw, 5 * ui, C_TRACK);
    for (int pass = 0; pass < 2; pass++)
        for (int k = 0; k < m; k++) {
            int i = order[k], is_you = i == you->slot;
            if (is_you != pass) continue;
            float f = fmodf(progress[i].distance, progress[i].lap_length) / progress[i].lap_length;
            float cx = bx + clampf(f, 0, 1) * bw, r = (is_you ? 9 : 6) * ui, cy = by + 2.5f * ui;
            const Car *c = NULL;
            for (int j = 0; j < count; j++)
                if (cars[j].slot == i) c = &cars[j];
            DWORD colour = is_you ? C_ACCENT : c ? car_colour(c) : C_AI;
            hexagon(L_FG, cx, cy, r + 1.2f * ui, faded(C_EDGE, i));
            hexagon(L_FG, cx, cy, r, faded(colour, i));
        }
    y += 30 * ui;

    /* Standings: place, name, gap to the leader */
    for (int k = 0; k < m; k++) {
        int i = order[k], is_you = i == you->slot;
        const Car *c = NULL;
        for (int j = 0; j < count; j++)
            if (cars[j].slot == i) c = &cars[j];
        DWORD colour = is_you ? C_WHITE : c ? car_colour(c) : C_AI;
        if (is_you) rect(L_FG, px + 4 * ui, y - 1 * ui, pw - 8 * ui, line_h, COL(47, 211, 245, 45));
        snprintf(buf, sizeof buf, "%d", k + 1);
        text(x, y, 26 * ui, is_you ? C_RED : C_WHITE, buf);
        float after = text(x + text_width(26 * ui, buf), y + 5 * ui, 16 * ui, is_you ? C_WHITE : C_DIM,
                           ordinal(k + 1) + strlen(buf));
        (void)after;
        text(x + 52 * ui, y, 26 * ui, colour, c && c->name[0] ? c->name : "?");
        /* Gaps from you: + behind you, - ahead of you (when you lead, all +).
           Without your own progress, from the leader. */
        int ref = mine && mine->laps >= 0 && mine->lap_length > 0 ? you->slot : order[0];
        if (i != ref) {
            float gap = total[ref] - total[i], len = progress[i].lap_length, a = fabsf(gap);
            const char *sign = gap >= 0 ? "+" : "-";
            if (a >= len)
                snprintf(buf, sizeof buf, "%s%d LAP%s", sign, (int)(a / len), a >= 2 * len ? "S" : "");
            else if (!g_mph)
                snprintf(buf, sizeof buf, "%s%.0f m", sign, a);
            else if (a * 1.09361f < 1760) /* with mph (F7): yards, miles from 1760 yd */
                snprintf(buf, sizeof buf, "%s%.0f yd", sign, a * 1.09361f);
            else
                snprintf(buf, sizeof buf, "%s%.1f mi", sign, a / 1609.344f);
            text(px + pw - pad - text_width(22 * ui, buf), y + 3 * ui, 22 * ui, colour, buf);
        }
        y += line_h;
    }
    return py + ph;
}

static void bar(float x, float y, float w, float ui, const char *label, float value, DWORD c,
                int centred) {
    text(x, y, 20 * ui, C_LABEL, label);
    float by = y + 23 * ui, bh = 8 * ui;
    rect(L_FG, x, by, w, bh, C_TRACK);
    if (!isfinite(value)) return;
    if (centred) {
        float mid = x + w * 0.5f, end = mid + clampf(value, -1, 1) * w * 0.5f;
        rect(L_FG, end < mid ? end : mid, by, fabsf(end - mid), bh, c);
        rect(L_FG, mid - 1 * ui, by - 2 * ui, 2 * ui, bh + 4 * ui, C_DIM);
    } else {
        rect(L_FG, x, by, clampf(value, 0, 1) * w, bh, c);
    }
}

/* Bottom right: a rev gauge in the style of the game's power bar: thick
   glowing cyan segments on an arc, a thin offset frame, notches without
   numbers, red past the red line and red stripes that light at the shift
   point; the gear and speed in its middle. */
#define C_SEG COL(47, 211, 245, 235)
#define C_SEG_HI COL(190, 248, 255, 255)
#define C_SEG_OFF COL(47, 211, 245, 38)
#define C_RED_ON COL(244, 63, 70, 240)
#define C_RED_OFF COL(244, 63, 70, 45)

/* A convex quad (xy: 4 corners in order) with its edges moved in by r. */
static void inset_quad(const float *xy, float r, float *out) {
    float area = 0;
    for (int i = 0; i < 4; i++) {
        int j = (i + 1) % 4;
        area += xy[2 * i] * xy[2 * j + 1] - xy[2 * j] * xy[2 * i + 1];
    }
    float sign = area > 0 ? 1.0f : -1.0f;
    float px[4], py[4], dx[4], dy[4]; /* each edge, moved in */
    for (int i = 0; i < 4; i++) {
        int j = (i + 1) % 4;
        float ex = xy[2 * j] - xy[2 * i], ey = xy[2 * j + 1] - xy[2 * i + 1], l = sqrtf(ex * ex + ey * ey);
        if (l < 1e-4f) l = 1e-4f;
        float nx = -ey / l * sign, ny = ex / l * sign; /* inward normal */
        px[i] = xy[2 * i] + nx * r, py[i] = xy[2 * i + 1] + ny * r, dx[i] = ex, dy[i] = ey;
    }
    for (int i = 0; i < 4; i++) { /* corner i: edges i-1 and i meet */
        int h = (i + 3) % 4;
        float den = dx[h] * dy[i] - dy[h] * dx[i];
        float t = fabsf(den) < 1e-6f ? 0 : ((px[i] - px[h]) * dy[i] - (py[i] - py[h]) * dx[i]) / den;
        out[2 * i] = px[h] + dx[h] * t, out[2 * i + 1] = py[h] + dy[h] * t;
    }
}

/* A convex quad (xy: 4 corners in order) with rounded corners: the quad
   inset by r, swept out by r in every direction, as one outline (so the
   shape is one layer and fades as one; overlapping copies of a translucent
   colour would stack up instead). */
static void rounded_quad(int layer, const float *xy, float r, DWORD c) {
    float in[8], nx[4], ny[4], ox[4 * 8], oy[4 * 8];
    int n = 0;
    inset_quad(xy, r, in);
    float area = 0;
    for (int i = 0; i < 4; i++) {
        int j = (i + 1) % 4;
        area += xy[2 * i] * xy[2 * j + 1] - xy[2 * j] * xy[2 * i + 1];
    }
    float sign = area > 0 ? 1.0f : -1.0f;
    for (int i = 0; i < 4; i++) { /* each edge's outward normal */
        int j = (i + 1) % 4;
        float ex = xy[2 * j] - xy[2 * i], ey = xy[2 * j + 1] - xy[2 * i + 1], l = sqrtf(ex * ex + ey * ey);
        if (l < 1e-4f) l = 1e-4f;
        nx[i] = ey / l * sign;
        ny[i] = -ex / l * sign;
    }
    enum { ARC = 6 }; /* points per corner */
    for (int i = 0; i < 4; i++) {
        int h = (i + 3) % 4; /* the corner is between edge h and edge i */
        float a0 = atan2f(ny[h], nx[h]), a1 = atan2f(ny[i], nx[i]), d = a1 - a0;
        while (d > 3.14159265f) d -= 6.2831853f;
        while (d < -3.14159265f) d += 6.2831853f;
        for (int k = 0; k < ARC; k++) {
            float a = a0 + d * k / ARC;
            ox[n] = in[2 * i] + cosf(a) * r;
            oy[n] = in[2 * i + 1] + sinf(a) * r;
            n++;
        }
    }
    float cx = (in[0] + in[2] + in[4] + in[6]) * 0.25f, cy = (in[1] + in[3] + in[5] + in[7]) * 0.25f;
    for (int k = 0; k < n; k++) {
        int j = (k + 1) % n;
        tri(layer, cx, cy, ox[k], oy[k], ox[j], oy[j], c);
    }
}

/* One zone of the gauge, a0 to a1, lit up to a_lit: radial stripes with
   rounded corners, pointing at the centre, glowing where lit; a faint dot in
   each empty stripe's place. */
static void gauge_zone(float cx, float cy, float r0, float r1, float a0, float a1, float a_lit, DWORD body,
                       DWORD glow, DWORD dots, float ui) {
    float rr = 3 * ui, rm = (r0 + r1) * 0.5f;
    const float w = 13 * ui / rm, pitch = 22 * ui / rm, slant = 0;
    int stripes = (int)((a1 - a0 - w - slant) / pitch) + 1;
    for (int k = 0; k < stripes; k++) {
        float s0 = a0 + pitch * k, s1 = s0 + w;
        if (s1 + slant <= a_lit) {
            /* inner edge s0..s1, outer edge shifted on by the slant */
            float xy[8] = {cx + cosf(s0) * r0, cy + sinf(s0) * r0, cx + cosf(s0 + slant) * r1, cy + sinf(s0 + slant) * r1,
                           cx + cosf(s1 + slant) * r1, cy + sinf(s1 + slant) * r1, cx + cosf(s1) * r0, cy + sinf(s1) * r0};
            float mx = (xy[0] + xy[2] + xy[4] + xy[6]) / 4, my = (xy[1] + xy[3] + xy[5] + xy[7]) / 4, halo[8];
            for (int q = 0; q < 8; q += 2)
                halo[q] = mx + (xy[q] - mx) * 1.6f, halo[q + 1] = my + (xy[q + 1] - my) * 1.6f;
            quad(L_BG, halo, glow);
            rounded_quad(L_FG, xy, rr, body);
        } else {
            /* the empty path: a dot under each stripe's place */
            float a = s0 + (w + slant) * 0.5f, d = 2.5f * ui;
            float x = cx + cosf(a) * rm, y = cy + sinf(a) * rm;
            float xy[8] = {x - d, y - d, x + d, y - d, x + d, y + d, x - d, y + d};
            quad(L_FG, xy, dots);
        }
    }
}

/* Whether the race's intro is over: the engine sound has left its silent
   1000 rpm since the track was loaded (or can't be read). The map and the
   gauge wait for it. */
static int engine_started(const Car *you) {
    Engine e;
    if (!g_engine_live && you && read_engine(you->mph, &e)) {
        if (fabsf(e.rpm - 1000.0f) < 0.5f) return 0;
        g_engine_live = 1;
    }
    return 1;
}

/* The start: any car's timer (cLaps+0xBC) running. The intro, its
   countdown included, plays letterboxed until then. */
#define CAMERA_AWAY 25.0f /* metres from your car: past it, a replay's camera */
static int race_clock_running(void) {
    Progress progress[16];
    int n = read_progress(progress, 16);
    for (int i = 0; i < n; i++)
        if (progress[i].laps >= 0 && isfinite(progress[i].time) && progress[i].time > 0.05f &&
            progress[i].time < 100000.0f)
            return 1;
    return 0;
}

static void build_speedometer(float px, float py, float size, float ui, const Car *you) {
    if (!you) return;
    Engine e;
    int has = read_engine(you->mph, &e);
    float cx = px + size * 0.5f, cy = py + size * 0.5f, R = size * 0.44f, band = 24 * ui;
    const float A0 = 2.3562f, SWEEP = 4.7124f; /* from bottom left, clockwise, 270 degrees */
    char buf[32];

    /* Before the start the car is held: speed 0, neutral, and the needle
       shows the engine sound's revs (or follows the throttle if they can't be
       read). The start: any car's timer
       (cLaps+0xBC) running. It is no single race clock: each car's restarts
       now and then (a respawn), so one car's alone can read 0 mid-race. */
    Progress progress[16];
    int n = read_progress(progress, 16), held = n > 0;
    for (int i = 0; i < n; i++)
        if (progress[i].laps >= 0 && isfinite(progress[i].time) && progress[i].time > 0.05f &&
            progress[i].time < 100000.0f)
            held = 0;
    float max_rpm = has ? e.max_rpm : 6000;
    static float revs = 1000;
    float rpm;
    if (held && has) {
        rpm = e.rpm;
        revs = rpm > 1000 ? rpm : 1000;
    } else if (held || you->wrecked) {
        float acc = you->accel > 0.02f ? clampf((you->accel - 0.02f) / 0.98f, 0, 1) : 0;
        float target = held ? 1000 + acc * (max_rpm * 0.97f - 1000) : 1000;
        revs += (target - revs) * (target > revs ? 0.12f : 0.06f);
        rpm = revs;
    } else {
        rpm = has ? e.rpm : 0;
        revs = rpm > 1000 ? rpm : 1000;
    }
    float top = max_rpm; /* the rev limiter: the red zone fills when the engine hits it */
    float red = max_rpm * 0.9f;
    /* The engine idles at ~1000 rpm: the gauge's zero is idle, so
       nothing lights until the revs rise past it. */
    const float IDLE_RPM = 1000.0f;
    float lit = clampf((rpm - IDLE_RPM) / (top - IDLE_RPM), 0, 1);

    /* Two zones of stripes, blue to the red line and red to the limiter */
    float a_red = A0 + SWEEP * clampf((red - IDLE_RPM) / (top - IDLE_RPM), 0, 1), a_lit = A0 + SWEEP * lit, gap = 0.035f;
    gauge_zone(cx, cy, R - band, R, A0, a_red - gap * 0.5f, a_lit, COL(47, 211, 245, 255), COL(47, 211, 245, 30),
               COL(47, 211, 245, 90), ui);
    gauge_zone(cx, cy, R - band, R, a_red + gap * 0.5f, A0 + SWEEP, a_lit,
               COL(244, 63, 70, 255), COL(244, 63, 70, 36), COL(244, 63, 70, 110), ui);

    /* The frame: a thin offset arc outside, a shorter one inside */
    arc(L_FG, cx, cy, R + 7 * ui, R + 9 * ui, A0, A0 + SWEEP, COL(47, 211, 245, 120));
    arc(L_FG, cx, cy, R - band - 9 * ui, R - band - 7 * ui, A0 + SWEEP * 0.08f, A0 + SWEEP * 0.62f,
        COL(47, 211, 245, 70));

    /* Notches every 1000 rpm, no numbers */
    for (int k = 1; k * 1000 <= (int)top; k++) {
        float a = A0 + SWEEP * clampf((k * 1000.0f - IDLE_RPM) / (top - IDLE_RPM), 0, 1), c = cosf(a), sn = sinf(a);
        float r0 = R + 12 * ui, r1 = R + (k % 5 == 0 ? 24 : 19) * ui;
        line(L_FG, cx + c * r0, cy + sn * r0, cx + c * r1, cy + sn * r1, 3 * ui,
             k * 1000 > red ? COL(244, 63, 70, 200) : COL(47, 211, 245, 170));
    }

    /* Shift stripes past the end of the arc, like the power bar's red ones */
    float along = dot3(you->vel, you->rot[2]);
    int shift = !held && !you->wrecked && has && rpm >= e.shift_rpm * 0.97f;
    int blink = (GetTickCount64() / 120) & 1;
    for (int k = 0; k < 3; k++) {
        float a = A0 + SWEEP + 0.10f + 0.085f * k, c = cosf(a), sn = sinf(a);
        float tx = -sn, ty = c; /* along the arc */
        float r0 = R - band + 2 * ui, r1 = R - 2 * ui, slant = 7 * ui;
        float xy[8] = {cx + c * r0, cy + sn * r0, cx + c * r1 + tx * slant, cy + sn * r1 + ty * slant,
                       cx + c * r1 + tx * (slant + 9 * ui), cy + sn * r1 + ty * (slant + 9 * ui),
                       cx + c * r0 + tx * 9 * ui, cy + sn * r0 + ty * 9 * ui};
        int on = shift && blink;
        if (on) {
            float mx = (xy[0] + xy[2] + xy[4] + xy[6]) / 4, my = (xy[1] + xy[3] + xy[5] + xy[7]) / 4, halo[8];
            for (int q = 0; q < 8; q += 2) {
                halo[q] = mx + (xy[q] - mx) * 1.8f;
                halo[q + 1] = my + (xy[q + 1] - my) * 1.8f;
            }
            quad(L_BG, halo, COL(244, 63, 70, 60));
        }
        quad(L_FG, xy, on ? C_RED_ON : C_RED_OFF);
    }

    /* Gear: N standing, held or wrecked (the car tumbles, then respawns: its
       speed means nothing), R rolling backwards */
    int stopped = held || you->wrecked;
    float speed = stopped ? 0 : len3(you->vel);
    if (stopped || speed < 0.5f) snprintf(buf, sizeof buf, "N");
    else if (along < -0.5f) snprintf(buf, sizeof buf, "R");
    else if (has) snprintf(buf, sizeof buf, "%d", e.gear);
    else snprintf(buf, sizeof buf, "-");
    float gs = 120 * ui;
    glow_text(cx - text_width(gs, buf) * 0.5f, cy - gs * 0.78f, gs, shift && blink ? C_RED : C_WHITE,
              shift ? C_GLOW_RED : C_GLOW, buf);

    snprintf(buf, sizeof buf, "%.0f", speed * (g_mph ? 2.23694f : 3.6f));
    float ss = 56 * ui;
    glow_text(cx - text_width(ss, buf) * 0.5f, cy + 14 * ui, ss, C_WHITE, C_GLOW, buf);
    const char *unit = g_mph ? "MPH" : "KM/H";
    /* The same dark halo as the key prompts: on a bright road the grey label
       was lost. */
    glow_text(cx - text_width(18 * ui, unit) * 0.5f, cy + 14 * ui + ss, 18 * ui, C_LABEL, COL(0, 0, 0, 120), unit);
    { /* under the gauge, centred: F7 and the units it switches to.
         (F11's prompt moved under the map; see draw_overlay.) */
        const char *to = g_mph ? "METRIC" : "IMPERIAL";
        float kh = 32 * ui;
        float kw7 = text_width(kh * 0.5f, "F7") + kh * 0.9f;
        float w = (kw7 > kh * 1.3f ? kw7 : kh * 1.3f) + kh * 0.3f +
                  text_width(kh * 0.62f, to);
        key_prompt(cx - w * 0.5f, py + size - kh, kh, ui, "F7", to);
    }
    if (g_ad_notice[0] && (LONG)(GetTickCount() - g_ad_notice_until) < 0) {
        DWORD left = g_ad_notice_until - GetTickCount();
        int alpha = left > 600 ? 235 : (int)(235 * (unsigned)left / 600);
        float ns = 44 * ui;
        glow_text(cx - text_width(ns, g_ad_notice) * 0.5f, cy - 150 * ui, ns,
                  COL(255, 255, 255, alpha), COL(0, 0, 0, alpha * 3 / 5), g_ad_notice);
    }

    if (g_debug) {
        float x = px - 250 * ui, y = py + size - 130 * ui, w = 230 * ui;
        rect(L_BG, x - 10 * ui, y - 10 * ui, w + 20 * ui, 140 * ui, C_PANEL);
        snprintf(buf, sizeof buf, "STEERING %+.2f", you->steer);
        bar(x, y, w, ui, buf, you->steer, C_WHITE, 1);
        float angle = drift_angle(you);
        snprintf(buf, sizeof buf, "SLIP %.1f DEG", angle);
        bar(x, y + 40 * ui, w, ui, buf, angle / 60.0f, you->drifting ? C_DRIFT : C_WHITE, 1);
        if (has) {
            snprintf(buf, sizeof buf, "%.0f RPM  %d/%d%s", e.rpm, e.gear, e.gears,
                     held ? " HELD" : "");
            text(x, y + 84 * ui, 20 * ui, C_LABEL, buf);
        }
    }
}

/* Whether a race is running: the race's frame counter moved in the last
   second (it stops in menus, the pause screen and loading), and you have not
   finished. The HUD is built while it runs; the game's own car-side HUD,
   not this, says when to hide it. */
/* 1 while the pause menu is open (online the race goes on behind it, so the
   frame counter does not stop). The FE manager's movie stack (slots at
   +0x0C, top index at +0x54) tops out at the movie named "pause" then
   (sampled live, 2026-12-12; in a race the top is TimerOverlay). This
   replaces the 0xD8B104 byte, which is also 1 in rotated/clean camera
   views. (Ported from the server mods copy.) */
static int pause_menu_open(void) {
    DWORD mgr = word(0x00D64E0Cu), top;
    char name[16];
    int depth;
    if (!mgr) return 0;
    depth = (int)word(mgr + 0x54);
    if (depth < 0 || depth > 8) return 0;
    top = word(mgr + 0x0C + 4 * depth);
    if (!top || !peek(top + 0x14, name, sizeof name - 1)) return 0;
    name[sizeof name - 1] = 0;
    return !strncmp(name, "pause", 5);
}

/* Racing for input purposes: a race is actually being driven. The ESC
   pause menu counts as a menu, not racing - offline the frame counter
   stops there anyway, but online the race goes on behind the pause, and
   the cursor and the steering hand-back must treat it as a menu (the
   cursor is freed there, arrow keys navigate the menu). */
static int ad_in_race_now(void) { return race_active_now() && !pause_menu_open(); }

/* Finished: your laps reach the race's lap count (read from your car's slot;
   the local player's own can read 0xDEADBEEF). The results screen follows. */
static int race_finished(const Car *you) {
    if (!you) return 0;
    Progress progress[16];
    int n = read_progress(progress, 16);
    int total, laps;
    if (you->slot < 0 || you->slot >= n) return 0;
    total = progress[you->slot].own_total;
    laps = progress[you->slot].laps;
    /* Your own total only, never the race-wide fallback: the tutorial
       has no lap limit (the drones' total reads 1, your own reads
       garbage), and borrowing that 1 ended the HUD at the first
       crossing. A real race's own total is a sane 1..99. */
    return total > 0 && total < 100 && laps > 0 && laps >= total;
}

static int race_running(const Car *you) {
    static DWORD last;
    static ULONGLONG moved;
    static int was = -1;
    int running = 0;
    if (you && word(RUN_STATE) == RUN_STATE_VTABLE) {
        DWORD race = word(RUN_STATE + 0x10), frame = race ? word(race + 0x1A738) : 0;
        ULONGLONG now = GetTickCount64();
        if (frame != last) moved = now, last = frame;
        running = frame && now - moved < 1000; /* stopped: loading, the results */
        /* The pause menu stops the frame counter offline; keep building
           anyway, so the game's own HUD can hide ours. */
        int paused = pause_menu_open();
        if (paused) running = 1;
        if (running && !paused && race_finished(you)) running = 0;
    }
    if (running != was) say("race %s", running ? "running: HUD on" : "stopped: HUD off");
    if (running && was != 1) want_game_font(); /* also a race first seen under way (hud=0, then F8) */
    was = running;
    return running;
}

/* The car-side HUD's fade in is the dial movies' own: DialsInfoD and
   DialsPowerD (resident.ark) play a 30-frame empty lead-in from the start of
   the race, then a linear alpha tween over 28 frames. At their 30 fps that is
   a 1.00 s hold and a 0.93 s fade. The game has no separate value for it (the
   alpha lives in the movie's timeline), so the movies' own animation is
   mirrored here. Out is instantaneous, as the game's is. */
#define HUD_IN_HOLD 1.00f
#define HUD_IN_FADE 0.933f
static void hud_fade(int hidden, int started) {
    static ULONGLONG last;
    static int was = -1, fade_in;
    static float shown; /* seconds since it came back */
    ULONGLONG now = GetTickCount64();
    float dt = last ? (float)(now - last) / 1000.0f : 0.0f;
    last = now;
    if (dt > 0.1f) dt = 0.1f; /* a hitch must not skip the fade */
    if (hidden) {
        if (hidden != was) fade_in = !started, shown = 0; /* it left before the race began */
        g_hud_alpha = 0.0f;
    } else if (fade_in) {
        shown += dt;
        g_hud_alpha = clampf((shown - HUD_IN_HOLD) / HUD_IN_FADE, 0.0f, 1.0f);
        if (g_hud_alpha >= 1.0f) fade_in = 0;
    } else {
        g_hud_alpha = 1.0f;
    }
    was = hidden;
}

/* A replay (an instant replay of a takedown, say) films from elsewhere: the
   camera far from your car. Logged with its distance, to tune. */
static int camera_away(const Car *you, const float (*cam)[4], int has_camera) {
    static int away;
    if (!you || !has_camera) return 0;
    float dc = sqrtf((cam[0][0] - you->pos[0]) * (cam[0][0] - you->pos[0]) +
                     (cam[0][1] - you->pos[1]) * (cam[0][1] - you->pos[1]) +
                     (cam[0][2] - you->pos[2]) * (cam[0][2] - you->pos[2]));
    int now_away = away ? dc > CAMERA_AWAY * 0.8f : dc > CAMERA_AWAY;
    if (now_away != away) say("camera %.1f m from your car: %s", dc, now_away ? "a replay?" : "back on you");
    away = now_away;
    return now_away;
}

/* Clock/join probe for combined-lobby debugging (2026-12-13: the guest's
   clock jumped back 13 s as a stand-in joined at the grid, then crashed).
   While a race is live, sample every 500 ms: log slot joins/leaves by
   vehicle identity, and any slot whose race time moves by more than the
   sample interval allows. Quiet while nothing changes: no heartbeat. */
static void probe_log(const Car *cars, int count, int live) {
    static ULONGLONG last;
    static float prev_time[16];
    static int prev_valid[16], present[16];
    static DWORD vehicle[16];
    static char names[16][33];
    if (!live) {
        last = 0;
        memset(prev_valid, 0, sizeof prev_valid);
        memset(present, 0, sizeof present);
        return;
    }
    ULONGLONG now = GetTickCount64();
    if (last && now - last < 500) return;
    last = now;
    int seen[16] = {0};
    for (int i = 0; i < count; i++) {
        int s = cars[i].slot;
        if (s < 0 || s >= 16) continue;
        seen[s] = 1;
        if (!present[s])
            say("join: slot %d (%s) vehicle 0x%lx", s, cars[i].name[0] ? cars[i].name : "?",
                (unsigned long)cars[i].vehicle);
        else if (vehicle[s] != cars[i].vehicle || strcmp(names[s], cars[i].name))
            say("join: slot %d (%s) vehicle changed 0x%lx -> 0x%lx", s,
                cars[i].name[0] ? cars[i].name : "?", (unsigned long)vehicle[s],
                (unsigned long)cars[i].vehicle);
        present[s] = 1;
        vehicle[s] = cars[i].vehicle;
        strcpy(names[s], cars[i].name);
    }
    for (int s = 0; s < 16; s++)
        if (present[s] && !seen[s]) {
            say("leave: slot %d (%s)", s, names[s][0] ? names[s] : "?");
            present[s] = 0;
            prev_valid[s] = 0;
            names[s][0] = 0;
        }
    /* For the server, which drives some of these: where the game has them. */
    SeenCar theirs[MAPFEED_CARS];
    int others = 0;
    for (int i = 0; i < count && g_server_map.n && others < MAPFEED_CARS; i++) {
        if (cars[i].local || cars[i].ai || cars[i].slot < 0) continue;
        SeenCar *s = &theirs[others++];
        memset(s, 0, sizeof *s);
        s->slot = (unsigned char)cars[i].slot;
        strncpy(s->name, cars[i].name, sizeof s->name - 1);
        for (int c = 0; c < 3; c++) s->pos[c] = cars[i].pos[c] - g_server_off[c];
    }
    mapfeed_report(theirs, others);
    if (g_track.from_game) {
        unsigned short shut[MAPFEED_CLOSED][2];
        int closed = 0;
        for (int l = 0; l < g_track.links && closed < MAPFEED_CLOSED; l++) {
            if (g_track.drivable[l]) continue;
            shut[closed][0] = (unsigned short)g_track.a[l];
            shut[closed++][1] = (unsigned short)g_track.b[l];
        }
        mapfeed_closed((const unsigned short (*)[2])shut, closed);
    }
    Progress pr[16];
    int n = read_progress(pr, 16);
    for (int i = 0; i < n; i++) {
        float t = pr[i].time;
        if (!isfinite(t) || t < 0) {
            prev_valid[i] = 0;
            continue;
        }
        if (prev_valid[i]) {
            float d = t - prev_time[i];
            if (d < -0.05f || d > 1.5f)
                say("clock jump: slot %d time %.3f -> %.3f (%+.3fs) laps=%d dist=%.1f", i,
                    (double)prev_time[i], (double)t, (double)d, pr[i].laps,
                    (double)pr[i].distance);
        }
        prev_time[i] = t;
        prev_valid[i] = 1;
    }
#ifdef OVERLAY_DEV
    /* Every second, what the game holds for each car, to set against the
       server's log of what it sent. */
    static ULONGLONG traced;
    if (now - traced < 1000) return;
    traced = now;
    for (int i = 0; i < count; i++) {
        const Car *c = &cars[i];
        const Progress *p = c->slot >= 0 && c->slot < n ? &pr[c->slot] : NULL;
        say("trace: slot %d (%s) %s flags %02x pos %.1f %.1f %.1f mph %.0f laps %d dist %.1f time %.3f",
            c->slot, c->name[0] ? c->name : "?", c->local ? "local" : c->ai ? "ai" : "remote",
            c->flags, (double)c->pos[0], (double)c->pos[1], (double)c->pos[2], (double)c->mph,
            p ? p->laps : -1, p ? (double)p->distance : 0.0, p ? (double)p->time : 0.0);
    }
#endif
}

/* UI scale from the render height: 0.75 at 1080p (a bit smaller than 1:1)
   and never below it. 720p used to halve everything to 0.5, leaving the
   prompt labels at 8 px, unreadable on the game's own italic font. */
static float ui_scale(float H) {
    float ui = H / 1080.0f * 0.75f;
    return ui < 0.75f ? 0.75f : ui;
}

static void build(float W, float H) {
    for (int i = 0; i < L_COUNT; i++) g_layers[i].n = 0;
    g_replace_count = 0;
    float ui = ui_scale(H);
    Car cars[16];
    int count = read_cars(cars, 16);
    /* The tutorial's staged drone cars sit below the track until they are
       respotted: leave them out, so they do not blink under the road. */
    int kept = 0;
    for (int i = 0; i < count; i++) {
        int is_you = cars[i].local && !cars[i].ai;
        if (!is_you && !cars[i].name[0] && under_track(&cars[i])) continue;
        cars[kept++] = cars[i];
    }
    count = kept;
    float cam[4][4];
    int has_camera = read_camera(cam);
    /* Which car is ours? (Ported from the server mods copy.) Bit 4
       clear + bit 3 clear is not enough where a host masters other
       stations' slots itself: they also read local-human. Take the
       candidate nearest the camera eye (the camera rides on the
       local car), prefer one with live inputs, and lock the slot
       only once the pick is confident (camera within ~12 m of it):
       grid/cinematic cameras at GO can sit nearer another car,
       and locking then anchored the whole race on the wrong car.
       Until confident, no car is shown as the player at all. */
    static int you_slot = -1;
    const Car *you = NULL, *sticky = NULL, *nearest = NULL, *active = NULL;
    float sticky_d2 = 1e30f, near_d2 = 1e30f, act_d2 = 1e30f;
    for (int i = 0; i < count; i++) {
        Car *c = &cars[i];
        if (!c->local || c->ai) continue;
        if (!you) you = c;
        float d2 = 1e30f;
        if (has_camera) {
            float dx = c->pos[0] - cam[0][0], dy = c->pos[1] - cam[0][1],
                  dz = c->pos[2] - cam[0][2];
            d2 = dx * dx + dy * dy + dz * dz;
            if (d2 < near_d2) near_d2 = d2, nearest = c;
        }
        if (c->accel > 0.02f || c->brake > 0.02f || fabsf(c->steer) > 0.02f) {
            if (d2 < act_d2) act_d2 = d2, active = c;
        }
        if (c->slot == you_slot) sticky = c, sticky_d2 = d2;
    }
    int confident = 0;
    if (sticky && (!has_camera || sticky_d2 <= 625.0f || !nearest || near_d2 >= 144.0f)) {
        you = sticky;
        confident = 1;
    } else if (active && act_d2 < 625.0f) {
        you = active;
        confident = 1;
    } else if (nearest) {
        you = nearest;
        confident = near_d2 < 144.0f;
    }
    int live = race_running(you); /* logs its changes and requests the game font */
    if (!live) you_slot = -1, g_map_span = 0; /* next race re-picks at the grid */
    if (!confident) you = NULL; /* not sure it is us: show nothing as the player */
    else if (you && you->slot != you_slot) {
        you_slot = you->slot;
        say("local car: slot %d (%s)", you->slot, you->name);
    }
    /* For the selector hook: which player record is ours (it latches
       "the game is driving" from that slot's entry flags each tick),
       and whether this race has a remote player car in it. */
    g_ad_your_player = you ? (LONG)you->player : 0;
    if (!you) InterlockedExchange(&g_ad_game_driving, 0);
    {
        int remote = 0;
        for (int i = 0; i < count; i++)
            if (cars[i].player && !cars[i].local) remote = 1;
        InterlockedExchange(&g_ad_online_remote, remote);
    }
    probe_log(cars, count, live);
#ifdef OVERLAY_DEV
#endif
    /* Your car's state words as they change, to learn what a wreck that the
       overlay misses (a survival bomb, say) looks like. */
    {
        static int last_state = -1, last_state2 = -1;
        static DWORD last_vstate = 0xFFFFFFFF;
        if (you && (you->car_state != last_state || you->car_state2 != last_state2 ||
                    you->state != last_vstate)) {
            say("your car: handling +0xF60 %d, +0xF64 %d, vehicle +0x67C 0x%lx%s", you->car_state,
                you->car_state2, (unsigned long)you->state, you->wrecked ? " (wrecked)" : "");
            last_state = you->car_state;
            last_state2 = you->car_state2;
            last_vstate = you->state;
        }
    }
    for (int i = 0; i < count; i++)
        for (int k = 0; k < 3; k++) cars[i].pos[k] += cars[i].vel[k] * g_lead;
    if (you) remember(you); /* a menu has no car */
    for (int i = 0; i < count; i++) {
        int slot = cars[i].slot;
        if (slot < 0 || slot >= 16) continue;
        float target = cars[i].wrecked ? WRECKED_ALPHA : 1.0f;
        if (g_car_alpha[slot] <= 0) g_car_alpha[slot] = target; /* first seen */
        g_car_alpha[slot] += (target - g_car_alpha[slot]) * 0.12f;
    }
    float margin = 24 * ui, mw = 440 * ui, mh = 360 * ui, gauge = 400 * ui;
    /* When the game hides its HUD, from the race's own state: the intro
       (until a car's race timer runs), the pause menu, your wreck (through
       its replay to the respawn), the camera cutting away (an instant
       replay), the results screen, and any moment without a race (loading,
       menus). The start is the race timer running; the engine's own start
       reads a car stopped at idle as "not started", so it is only asked for
       the map's shortcut memory in read_track_graph. */
    engine_started(you);
    int started = you && race_clock_running();
    int away = camera_away(you, (const float (*)[4])cam, has_camera);
    int finished = race_finished(you);
    /* Hide from the race's own state, not from the game's car-side
       HUD quad: that quad also stops in the rotated/front/bumper
       cameras, where this HUD should stay visible (the player
       switched the view, the race is on). Every state that should
       hide it is explicit here: no race (live), before the start
       (started), the pause menu (by its movie name), your wreck,
       a camera cut away (replays/cinematics: away), the results
       (finished). (Ported from the server mods copy's gate.) */
    int hidden = !you || !live || !started || pause_menu_open() || you->wrecked || away || finished;
    hud_fade(hidden, started);
    /* Gone the same instant the game's own HUD goes; back over its fade.
       Without a car there is nothing to draw anyway. */
    if (!you) return;
    if (g_hud_alpha <= 0.004f) return;

    g_world_layer = L_MAP;
    /* The map and the gauge wait for the start and stop on the results
       screen; the game's own UI covers the intro, the pause, wrecks and
       replays. */
    int showing = started && !finished;
    /* Who is driving you right now: your auto-drive (cyan), the game's
       own takeover (grey), or you. */
    int user_ad = ad_user_driving();
    int any_ad = user_ad || g_ad_game_driving;
    /* Forza's disc: a flat cut across the bottom at cut_y (a prompt height
       and a gap above the screen margin), the F11 prompt fitted under
       the flat. The rect reaches cut_depth below the chord, so the disc
       (mh tall, inscribed in the rect) is bigger than the part above the
       cut that survives. */
    float cut_y = H - margin - 42 * ui;
    float map_top = cut_y + 36 * ui - mh;
    g_map_cut_y = cut_y;
    if ((showing && !g_ad_was_showing && any_ad) || (any_ad && showing && !g_ad_was_ai)) {
        g_ad_anim_t0 = GetTickCount(); /* the ring sweeps in from top-centre */
        g_ad_ring_off_t0 = 0;
    }
    if (any_ad)
        g_ad_ring_col = user_ad ? COL(64, 220, 255, 235) : COL(148, 158, 172, 235);
    else if (g_ad_was_ai && showing)
        g_ad_ring_off_t0 = GetTickCount(); /* auto-drive dropped: the ring sweeps back out */
    g_ad_was_showing = showing;
    g_ad_was_ai = any_ad && showing;
    if (showing) build_map(margin, map_top, mw, mh, ui, cars, count, you, has_camera ? cam : NULL);
    float under = build_standings(margin, margin, ui, cars, count, you);
    if (under > margin) {
        float kh = 36 * ui, x = key_prompt(margin, under + 10 * ui, kh, ui, "F8", "HIDE");
        key_prompt(x + 24 * ui, under + 10 * ui, kh, ui, "F10", g_debug ? "DEBUG OFF" : "DEBUG");
    }
    if (showing) {
        float kh = 32 * ui;
        /* Centred under the disc's flat bottom, with a gap: the F11
           prompt. Its label is the button's name and never changes
           ("AUTODRIVE"); who is driving is a separate status line along
           the bottom inside the disc, under the centred car marker and
           above the prompt - cyan "AUTO-DRIVE ON" for yours, grey
           "AI DRIVING" for the game's own takeover (Forza-style ring
           round the disc sweeping in from top-centre likewise). The
           map zoom follows speed (see build_map), so there is no zoom
           key any more. */
        if (!ad_online_blocked()) { /* no prompt for what F11 would refuse */
            const char *label = "AUTODRIVE";
            float kw = text_width(kh * 0.5f, "F11") + kh * 0.9f;
            float total = (kw > kh * 1.3f ? kw : kh * 1.3f) + kh * 0.3f +
                          text_width(kh * 0.62f, label);
            key_prompt(margin + mw * 0.5f - total * 0.5f, H - margin - kh, kh, ui, "F11", label);
        }
        if (any_ad) {
            const char *status = user_ad ? "AUTO-DRIVE ON" : "AI DRIVING";
            DWORD status_col = user_ad ? COL(64, 220, 255, 255) : COL(205, 214, 226, 255);
            float ss = kh * 0.62f;
            float sw = text_width(ss, status);
            glow_text(margin + mw * 0.5f - sw * 0.5f, cut_y - ss - 10 * ui, ss,
                      status_col, COL(0, 0, 0, 200), status);
        }
        if (any_ad || (g_ad_ring_off_t0 && (LONG)(GetTickCount() - g_ad_ring_off_t0) < 800)) {
            /* The ring round the disc, clipped at its flat bottom like
               the disc itself: the arc simply ends at the chord, with
               no border along the flat. It sweeps in from top-centre in
               both directions at once (clockwise and anticlockwise arms
               meeting at the bottom, below the flat), then stays whole.
               When auto-drive drops it sweeps back out the same way
               (prog runs 1 -> 0) instead of vanishing. */
            float cxm = margin + mw * 0.5f;
            float cym = map_top + mh * 0.5f;
            float rad = mh * 0.5f + 2 * ui, bw = 1.5f * ui;
            float prog = any_ad ? (float)(GetTickCount() - g_ad_anim_t0) / 800.0f
                                : 1.0f - (float)(GetTickCount() - g_ad_ring_off_t0) / 800.0f;
            DWORD ring_col = any_ad ? (user_ad ? COL(64, 220, 255, 235) : COL(148, 158, 172, 235))
                                     : g_ad_ring_col;
            int steps, i, side;
            if (prog > 1.0f) prog = 1.0f;
            if (prog < 0.0f) prog = 0.0f;
            steps = (int)(36 * prog); /* per arm; 36 steps x 2 arms = the full circle */
            for (side = 0; side < 2; side++) {
                float dir = side == 0 ? 1.0f : -1.0f;
                for (i = 0; i < steps; i++) {
                    float a0 = -1.5707963f + dir * 6.2831853f * (float)i / 72;
                    float a1 = -1.5707963f + dir * 6.2831853f * (float)(i + 1) / 72;
                    float pts[8];
                    if (cym + sinf((a0 + a1) * 0.5f) * rad > cut_y) continue; /* below the flat */
                    pts[0] = cxm + cosf(a0) * (rad - bw);
                    pts[1] = cym + sinf(a0) * (rad - bw);
                    pts[2] = cxm + cosf(a0) * (rad + bw);
                    pts[3] = cym + sinf(a0) * (rad + bw);
                    pts[4] = cxm + cosf(a1) * (rad + bw);
                    pts[5] = cym + sinf(a1) * (rad + bw);
                    pts[6] = cxm + cosf(a1) * (rad - bw);
                    pts[7] = cym + sinf(a1) * (rad - bw);
                    quad(L_FG, pts, ring_col);
                }
            }
        }
    }
    if (showing) build_speedometer(W - gauge - margin, H - gauge - margin, gauge, ui, you);
    if (g_debug && has_camera) {
        View v;
        camera_view(&v, cam, 0, 0, W, H);
        g_world_layer = L_WORLD;
        g_label_bounds.left = g_label_bounds.top = 0;
        g_label_bounds.right = (LONG)W;
        g_label_bounds.bottom = (LONG)H;
        draw_world(&v, ui, cars, count, you);
#ifdef OVERLAY_DEV
        memcpy(g_wall_from, you->pos, sizeof g_wall_from);
        g_wall_screen = 1;
        draw_walls(&v, ui); /* the walls and obstacle boxes, on the road itself */
#endif
        g_world_layer = L_MAP;
    }
}

/* ---- Rendering ----------------------------------------------------------- */

/* The map is drawn opaque into g_map_rt, then onto the screen faded at its
   sides: fading the finished picture, not each piece of road, so where road
   pieces overlap nothing shows through. A render target lives in the default
   pool and must be gone before the device resets: hook_reset releases it, and
   so does the first frame after g_release_rt is set (unloading). */
static HRESULT WINAPI hook_reset(IDirect3DDevice9 *d, D3DPRESENT_PARAMETERS *pp);
static void hook_reset_slot(void **vtable);
static IDirect3DTexture9 *g_map_rt;
static int g_map_rt_w, g_map_rt_h, g_map_offscreen;
static volatile LONG g_release_rt;
/* Set when unloading: the next frame releases the font's texture too. The
   static CRT allocates from the game's own heap and D3D's managed textures
   keep a copy in its address space, so whatever is left on unloading stays
   for the game's lifetime: each reload used to leak several MB, and a
   32-bit game ran out of memory after twenty of them. */
static volatile LONG g_release_all;
static void release_map_rt(void) {
    if (g_map_rt) IDirect3DTexture9_Release(g_map_rt);
    g_map_rt = NULL;
}

static void flush(IDirect3DDevice9 *d, int layer, int textured) {
    Layer *l = &g_layers[layer];
    if (!l->n || (textured && !g_texture)) return;
    if (textured) {
        IDirect3DDevice9_SetTexture(d, 0, (IDirect3DBaseTexture9 *)g_texture);
        IDirect3DDevice9_SetTextureStageState(d, 0, D3DTSS_COLOROP, D3DTOP_MODULATE);
        IDirect3DDevice9_SetTextureStageState(d, 0, D3DTSS_ALPHAOP, D3DTOP_MODULATE);
    } else {
        IDirect3DDevice9_SetTexture(d, 0, NULL);
        IDirect3DDevice9_SetTextureStageState(d, 0, D3DTSS_COLOROP, D3DTOP_SELECTARG2);
        IDirect3DDevice9_SetTextureStageState(d, 0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG2);
    }
    /* The map is clipped to its panel. The letterbox bars no longer need to
       clip anything: the HUD is drawn under the game's UI, so the bars cover
       whatever part of it they overlap. */
    if (layer == L_MAP && !g_map_offscreen) {
        RECT sc = g_map_rect;
        if (sc.left >= sc.right || sc.top >= sc.bottom) return;
        IDirect3DDevice9_SetRenderState(d, D3DRS_SCISSORTESTENABLE, TRUE);
        IDirect3DDevice9_SetScissorRect(d, &sc);
    } else {
        IDirect3DDevice9_SetRenderState(d, D3DRS_SCISSORTESTENABLE, FALSE);
    }
    /* The map's coverage pass accumulates alpha, so it is faded when it is
       composited instead. */
    Vtx *vtx = l->v;
    int fading = g_hud_alpha < 0.999f && !(layer == L_MAP && g_map_offscreen);
    if (fading) {
        static Vtx *scratch;
        static int cap;
        if (cap < l->n) {
            Vtx *grown = (Vtx *)realloc(scratch, sizeof(Vtx) * l->n);
            if (grown) scratch = grown, cap = l->n;
            else fading = 0;
        }
        if (fading) {
            for (int i = 0; i < l->n; i++) {
                DWORD c = l->v[i].colour;
                DWORD a = (DWORD)(((c >> 24) & 0xFF) * g_hud_alpha);
                scratch[i] = l->v[i];
                scratch[i].colour = (a << 24) | (c & 0x00FFFFFFu);
            }
            vtx = scratch;
        }
    }
    int r = 0;
    for (int i = 0; i < l->n;) {
        /* the next run: up to the next replace range's edge (offscreen map only) */
        int replace = 0, end = l->n;
        if (layer == L_MAP && g_map_offscreen) {
            while (r < g_replace_count && g_replace_to[r] <= i) r++;
            if (r < g_replace_count) {
                if (i >= g_replace_from[r]) replace = 1, end = g_replace_to[r];
                else end = g_replace_from[r];
            }
        }
        if (end - i > 30000) end = i + 30000;
        if (replace) IDirect3DDevice9_SetRenderState(d, D3DRS_ALPHABLENDENABLE, FALSE);
        IDirect3DDevice9_DrawPrimitiveUP(d, D3DPT_TRIANGLELIST, (end - i) / 3, vtx + i, sizeof(Vtx));
        if (replace) IDirect3DDevice9_SetRenderState(d, D3DRS_ALPHABLENDENABLE, TRUE);
        i = end;
    }
}

#define FADE_X 0.28f /* of the map's width, faded on each side */
#define FADE_Y 0.32f
static float fade_at(float t, float band) { /* t: 0..1 across */
    float e = clampf(fminf(t, 1 - t) / band, 0, 1);
    return e * e * (3 - 2 * e);
}

/* 0: could not, draw the map straight onto the screen instead. */
static int draw_map_offscreen(IDirect3DDevice9 *d, IDirect3DSurface9 *backbuffer) {
    Layer *l = &g_layers[L_MAP];
    int w = g_map_rect.right - g_map_rect.left, h = g_map_rect.bottom - g_map_rect.top;
    if (!l->n || w <= 0 || h <= 0) return 1;
    if ((*(void ***)d)[16] != (void *)hook_reset) return 0; /* a Reset would fail with it alive */
    if (g_map_rt && (g_map_rt_w != w || g_map_rt_h != h)) release_map_rt();
    if (!g_map_rt) {
        static int complained;
        if (FAILED(IDirect3DDevice9_CreateTexture(d, w, h, 1, D3DUSAGE_RENDERTARGET, D3DFMT_A8R8G8B8,
                                                  D3DPOOL_DEFAULT, &g_map_rt, NULL))) {
            g_map_rt = NULL;
            if (!complained++) say("map render target failed: the map is drawn without its fade");
            return 0;
        }
        g_map_rt_w = w, g_map_rt_h = h;
    }
    IDirect3DSurface9 *surface = NULL;
    if (FAILED(IDirect3DTexture9_GetSurfaceLevel(g_map_rt, 0, &surface))) return 0;
    IDirect3DDevice9_SetRenderTarget(d, 0, surface);
    IDirect3DDevice9_SetRenderState(d, D3DRS_SCISSORTESTENABLE, FALSE);
    IDirect3DDevice9_Clear(d, 0, NULL, D3DCLEAR_TARGET, 0, 1.0f, 0);
    for (int i = 0; i < l->n; i++) l->v[i].x -= (float)g_map_rect.left, l->v[i].y -= (float)g_map_rect.top;
    /* alpha accumulates as coverage; colour ends up premultiplied */
    IDirect3DDevice9_SetRenderState(d, D3DRS_SEPARATEALPHABLENDENABLE, TRUE);
    IDirect3DDevice9_SetRenderState(d, D3DRS_SRCBLENDALPHA, D3DBLEND_ONE);
    IDirect3DDevice9_SetRenderState(d, D3DRS_DESTBLENDALPHA, D3DBLEND_INVSRCALPHA);
    g_map_offscreen = 1;
    flush(d, L_MAP, 0);
    g_map_offscreen = 0;
    IDirect3DDevice9_SetRenderState(d, D3DRS_SEPARATEALPHABLENDENABLE, FALSE);
    IDirect3DDevice9_SetRenderTarget(d, 0, backbuffer);
    IDirect3DSurface9_Release(surface);

    /* Onto the screen as a grid, each corner scaled by the fade */
    enum { GX = 24, GY = 28 };
    l->n = 0;
    for (int y = 0; y < GY; y++)
        for (int x = 0; x < GX; x++) {
            float u[2] = {(float)x / GX, (float)(x + 1) / GX}, v[2] = {(float)y / GY, (float)(y + 1) / GY};
            DWORD c[2][2];
            for (int a = 0; a < 2; a++)
                for (int b = 0; b < 2; b++) {
                    /* Circular clip (the map is a disc, like Forza's):
                       fade by pixel distance from the rect centre
                       against a radius of half the height, and cut flat
                       at g_map_cut_y (the disc's bottom chord, above the
                       F11 prompt). */
                    float dx = (u[a] - 0.5f) * w, dy = (v[b] - 0.5f) * h;
                    float rr = sqrtf(dx * dx + dy * dy), rad = 0.5f * h;
                    float cf = (rad - rr) / (0.05f * h) + 0.5f;
                    float cutf = (g_map_cut_y - ((float)g_map_rect.top + v[b] * h)) /
                                     (0.03f * h) +
                                 0.5f;
                    if (cf > 1.0f) cf = 1.0f;
                    if (cf < 0.0f) cf = 0.0f;
                    if (cutf > 1.0f) cutf = 1.0f;
                    if (cutf < 0.0f) cutf = 0.0f;
                    cf *= cutf;
                    DWORD f = (DWORD)(255 * g_hud_alpha * fade_at(u[a], FADE_X) *
                                      fade_at(v[b], FADE_Y) * cf);
                    c[a][b] = (f << 24) | (f << 16) | (f << 8) | f;
                }
            float x0 = g_map_rect.left + u[0] * w, x1 = g_map_rect.left + u[1] * w;
            float y0 = g_map_rect.top + v[0] * h, y1 = g_map_rect.top + v[1] * h;
            put(L_MAP, x0, y0, c[0][0], u[0], v[0]);
            put(L_MAP, x1, y0, c[1][0], u[1], v[0]);
            put(L_MAP, x1, y1, c[1][1], u[1], v[1]);
            put(L_MAP, x0, y0, c[0][0], u[0], v[0]);
            put(L_MAP, x1, y1, c[1][1], u[1], v[1]);
            put(L_MAP, x0, y1, c[0][1], u[0], v[1]);
        }
    IDirect3DDevice9_SetTexture(d, 0, (IDirect3DBaseTexture9 *)g_map_rt);
    IDirect3DDevice9_SetTextureStageState(d, 0, D3DTSS_COLOROP, D3DTOP_MODULATE);
    IDirect3DDevice9_SetTextureStageState(d, 0, D3DTSS_ALPHAOP, D3DTOP_MODULATE);
    IDirect3DDevice9_SetSamplerState(d, 0, D3DSAMP_MINFILTER, D3DTEXF_POINT);
    IDirect3DDevice9_SetSamplerState(d, 0, D3DSAMP_MAGFILTER, D3DTEXF_POINT);
    IDirect3DDevice9_SetRenderState(d, D3DRS_SRCBLEND, D3DBLEND_ONE); /* premultiplied */
    IDirect3DDevice9_DrawPrimitiveUP(d, D3DPT_TRIANGLELIST, l->n / 3, l->v, sizeof(Vtx));
    IDirect3DDevice9_SetRenderState(d, D3DRS_SRCBLEND, D3DBLEND_SRCALPHA);
    IDirect3DDevice9_SetSamplerState(d, 0, D3DSAMP_MINFILTER, D3DTEXF_LINEAR);
    IDirect3DDevice9_SetSamplerState(d, 0, D3DSAMP_MAGFILTER, D3DTEXF_LINEAR);
    IDirect3DDevice9_SetTexture(d, 0, NULL);
    return 1;
}

static void setup_states(IDirect3DDevice9 *d) {
    static const DWORD states[][2] = {
        {D3DRS_ZENABLE, FALSE}, {D3DRS_ZWRITEENABLE, FALSE}, {D3DRS_ALPHATESTENABLE, FALSE},
        {D3DRS_ALPHABLENDENABLE, TRUE}, {D3DRS_SRCBLEND, D3DBLEND_SRCALPHA},
        {D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA}, {D3DRS_BLENDOP, D3DBLENDOP_ADD},
        {D3DRS_SEPARATEALPHABLENDENABLE, FALSE}, {D3DRS_CULLMODE, D3DCULL_NONE},
        {D3DRS_LIGHTING, FALSE}, {D3DRS_FOGENABLE, FALSE}, {D3DRS_STENCILENABLE, FALSE},
        {D3DRS_FILLMODE, D3DFILL_SOLID}, {D3DRS_COLORWRITEENABLE, 0xF},
        {D3DRS_SRGBWRITEENABLE, FALSE}, {D3DRS_CLIPPING, TRUE}, {D3DRS_SHADEMODE, D3DSHADE_GOURAUD},
        {D3DRS_SCISSORTESTENABLE, FALSE},
        {D3DRS_MULTISAMPLEANTIALIAS, FALSE}, {D3DRS_ANTIALIASEDLINEENABLE, FALSE},
    };
    for (size_t i = 0; i < sizeof states / sizeof states[0]; i++)
        IDirect3DDevice9_SetRenderState(d, (D3DRENDERSTATETYPE)states[i][0], states[i][1]);
    IDirect3DDevice9_SetVertexShader(d, NULL);
    IDirect3DDevice9_SetPixelShader(d, NULL);
    IDirect3DDevice9_SetFVF(d, VTX_FVF);
    IDirect3DDevice9_SetTextureStageState(d, 0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
    IDirect3DDevice9_SetTextureStageState(d, 0, D3DTSS_COLORARG2, D3DTA_DIFFUSE);
    IDirect3DDevice9_SetTextureStageState(d, 0, D3DTSS_ALPHAARG1, D3DTA_TEXTURE);
    IDirect3DDevice9_SetTextureStageState(d, 0, D3DTSS_ALPHAARG2, D3DTA_DIFFUSE);
    IDirect3DDevice9_SetTextureStageState(d, 0, D3DTSS_TEXCOORDINDEX, 0);
    IDirect3DDevice9_SetTextureStageState(d, 0, D3DTSS_TEXTURETRANSFORMFLAGS, D3DTTFF_DISABLE);
    IDirect3DDevice9_SetTextureStageState(d, 1, D3DTSS_COLOROP, D3DTOP_DISABLE);
    IDirect3DDevice9_SetTextureStageState(d, 1, D3DTSS_ALPHAOP, D3DTOP_DISABLE);
    IDirect3DDevice9_SetSamplerState(d, 0, D3DSAMP_MINFILTER, D3DTEXF_LINEAR);
    IDirect3DDevice9_SetSamplerState(d, 0, D3DSAMP_MAGFILTER, D3DTEXF_LINEAR);
    IDirect3DDevice9_SetSamplerState(d, 0, D3DSAMP_MIPFILTER, D3DTEXF_LINEAR);
    IDirect3DDevice9_SetSamplerState(d, 0, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
    IDirect3DDevice9_SetSamplerState(d, 0, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
    IDirect3DDevice9_SetSamplerState(d, 0, D3DSAMP_SRGBTEXTURE, FALSE);
}

static int key_pressed(int vk) {
    static SHORT previous[256];
    SHORT now = GetAsyncKeyState(vk) & 0x8000;
    int pressed = now && !previous[vk];
    previous[vk] = now;
    return pressed;
}

int game_has_focus(void) {
    DWORD pid = 0;
    GetWindowThreadProcessId(GetForegroundWindow(), &pid);
    return pid == GetCurrentProcessId();
}

static volatile LONG g_failed;

/* Settings from overlay.ini next to the DLL, read every 30 frames:
     lead = seconds   moves every car along its velocity before drawing, to
                      line its box up with the frame on screen
     width_scale = k  each road edge is the node's width (+0x40) times k
                      from its centre (default 0.5: the width is the full
                      width) */
static void read_settings(void) {
    char path[MAX_PATH], value[32];
    snprintf(path, sizeof path, "%s\\overlay.ini", g_dir);
    GetPrivateProfileStringA("overlay", "lead", "0.033", value, sizeof value, path);
    float lead = (float)atof(value);
    if (lead != g_lead) say("lead %.4f s", lead);
    g_lead = lead;
    GetPrivateProfileStringA("overlay", "units", "kmh", value, sizeof value, path);
    g_mph = _stricmp(value, "mph") == 0;
    GetPrivateProfileStringA("overlay", "width_scale", "0.5", value, sizeof value, path);
    float scale = (float)atof(value);
    if (scale > 0 && scale != g_width_scale) say("width_scale %.3f", scale);
    if (scale > 0) g_width_scale = scale;
    GetPrivateProfileStringA("overlay", "autodrive", "0", value, sizeof value, path);
    if ((atoi(value) != 0) != (int)g_autodrive)
        say("auto-drive %s (overlay.ini)", atoi(value) ? "restored on" : "off");
    g_autodrive = atoi(value) != 0;
}

/* Copy a render target to a system-memory surface and save it as a 32-bit
   top-down BMP next to the DLL. */
static void write_surface_bmp(IDirect3DDevice9 *d, IDirect3DSurface9 *source,
                              const D3DSURFACE_DESC *desc, const char *name) {
    IDirect3DSurface9 *copy = NULL;
    D3DLOCKED_RECT locked;
    if (SUCCEEDED(IDirect3DDevice9_CreateOffscreenPlainSurface(d, desc->Width, desc->Height, desc->Format,
                                                               D3DPOOL_SYSTEMMEM, &copy, NULL)) &&
        SUCCEEDED(IDirect3DDevice9_GetRenderTargetData(d, source, copy)) &&
        SUCCEEDED(IDirect3DSurface9_LockRect(copy, &locked, NULL, D3DLOCK_READONLY))) {
        char path[MAX_PATH];
        snprintf(path, sizeof path, "%s\\%s", g_dir, name);
        FILE *f = fopen(path, "wb");
        if (f) {
            DWORD row = desc->Width * 4, image = row * desc->Height;
            BITMAPFILEHEADER fh = {0};
            BITMAPINFOHEADER ih = {0};
            fh.bfType = 0x4D42;
            fh.bfOffBits = sizeof fh + sizeof ih;
            fh.bfSize = fh.bfOffBits + image;
            ih.biSize = sizeof ih;
            ih.biWidth = (LONG)desc->Width;
            ih.biHeight = -(LONG)desc->Height; /* top-down */
            ih.biPlanes = 1;
            ih.biBitCount = 32;
            ih.biCompression = BI_RGB;
            fwrite(&fh, sizeof fh, 1, f);
            fwrite(&ih, sizeof ih, 1, f);
            for (UINT y = 0; y < desc->Height; y++) fwrite((BYTE *)locked.pBits + y * locked.Pitch, row, 1, f);
            fclose(f);
            say("wrote %s (%ux%u)", name, desc->Width, desc->Height);
        }
        IDirect3DSurface9_UnlockRect(copy);
    } else {
        say("could not read %s back", name);
    }
    if (copy) IDirect3DSurface9_Release(copy);
}

/* Saves the finished frame to capture.bmp when capture.request appears next
   to the DLL (checked every 30 frames), so the screen can be looked at from
   outside while the game is in exclusive fullscreen. */
static void capture(IDirect3DDevice9 *d, IDirect3DSurface9 *backbuffer, const D3DSURFACE_DESC *desc) {
    char request[MAX_PATH];
    snprintf(request, sizeof request, "%s\\capture.request", g_dir);
    if (g_frames % 30 || GetFileAttributesA(request) == INVALID_FILE_ATTRIBUTES) return;
    DeleteFileA(request);
    if (desc->Format != D3DFMT_X8R8G8B8 && desc->Format != D3DFMT_A8R8G8B8) {
        say("capture: back buffer format %d not supported", (int)desc->Format);
        return;
    }
    IDirect3DSurface9 *source = backbuffer, *resolved = NULL, *copy = NULL;
    if (desc->MultiSampleType != D3DMULTISAMPLE_NONE) {
        if (FAILED(IDirect3DDevice9_CreateRenderTarget(d, desc->Width, desc->Height, desc->Format,
                                                       D3DMULTISAMPLE_NONE, 0, FALSE, &resolved, NULL)) ||
            FAILED(IDirect3DDevice9_StretchRect(d, backbuffer, NULL, resolved, NULL, D3DTEXF_NONE))) {
            say("capture: could not resolve the multisampled back buffer");
            if (resolved) IDirect3DSurface9_Release(resolved);
            return;
        }
        source = resolved;
    }
    write_surface_bmp(d, source, desc, "capture.bmp");
    if (copy) IDirect3DSurface9_Release(copy);
    if (resolved) IDirect3DSurface9_Release(resolved);
}

static int g_self_draw; /* our own draws are not the game's */
static volatile LONG g_hud_drawn; /* the HUD is already on this frame */
static void *g_frame_surf;         /* the surface the finished frame is copied from */
static void ui_install(IDirect3DDevice9 *d);
static DWORD g_movie_obj;      /* the in-race HUD movie's texture descriptor */
static DWORD g_movie_pass;     /* the pass block that carries its size */
static int g_movie_size_ok;    /* the movie target has been resized */
static void movie_patch_size(void);

static const GUID IID_OverlayTex9 = {0x85c31227, 0x3de5, 0x4f00,
                                     {0x9b, 0x3a, 0xf1, 0x1a, 0xc3, 0x8c, 0x18, 0xb5}};

/* The HUD itself: states and targets set up around the built layers, then put
   back exactly as they were. Called from inside the game's frame (begin_scene =
   0, drawing into the target the game is filling) or at Present (begin_scene =
   1, into the backbuffer). */
/* The F10 debug graph, top-right: frame interval (cyan) and our draw
   time (orange) on one 0-50 ms axis, one sample per Present. */
static void draw_perf(float W, float H) {
    if (!g_debug || !g_perf_n) return;
    float ui = ui_scale(H);
    float margin = 18 * ui, pw = 380 * ui;
    int tlines = g_perf_tgroup_n < 18 ? g_perf_tgroup_n : 18;
    float ph = 128 * ui + (g_perf_tgroup_n ? (24 + tlines * 16) * ui : 0);
    float x = W - pw - margin, y = margin;
    panel(x, y, pw, ph, ui);
    float px = x + 10 * ui, pw2 = pw - 20 * ui;
    float ptop = y + 32 * ui, ph2 = 128 * ui - 42 * ui, bottom = ptop + ph2;
    for (int k = 0; k < 2; k++) {
        float gy = bottom - (k ? 33.3f : 16.7f) / 50.0f * ph2;
        rect(L_FG, px, gy, pw2, 1 * ui, COL(255, 255, 255, 50));
    }
    int oldest = (g_perf_head - g_perf_n + PERF_N) % PERF_N;
    for (int s = 0; s < 2; s++) {
        DWORD c = s ? COL(255, 170, 60, 255) : COL(64, 220, 255, 255);
        float prevx = 0, prevy = 0;
        for (int i = 0; i < g_perf_n; i++) {
            float v = s ? g_perf_ovl[(oldest + i) % PERF_N] : g_perf_frame[(oldest + i) % PERF_N];
            if (v > 50.0f) v = 50.0f;
            float sx = px + pw2 * (float)i / (PERF_N - 1);
            float sy = bottom - v / 50.0f * ph2;
            if (i) line(L_FG, prevx, prevy, sx, sy, 1.5f * ui, c);
            prevx = sx, prevy = sy;
        }
    }
    float avg_f, avg_o, max_f;
    perf_avgs(&avg_f, &avg_o, &max_f);
    char buf[96];
    float ts = 14 * ui;
    text(x + 10 * ui, y + 8 * ui, ts, C_WHITE, "PERF ms");
    snprintf(buf, sizeof buf, "FRAME %.1fms %.0ffps  DRAW %.2fms %.1f%%",
             avg_f, avg_f > 0 ? 1000.0f / avg_f : 0.0f, avg_o, avg_f > 0 ? avg_o / avg_f * 100.0f : 0.0f);
    text(x + pw - 10 * ui - text_width(ts, buf), y + 8 * ui, ts, C_LABEL, buf);
    if (g_perf_tgroup_n) {
        float ty = y + 128 * ui + 4 * ui;
        snprintf(buf, sizeof buf, "THREADS %d", g_perf_thread_total);
        text(x + 10 * ui, ty, ts, C_WHITE, buf);
        ty += 18 * ui;
        for (int i = 0; i < tlines; i++) {
            const PerfThreadGroup *g = &g_perf_tgroups[i];
            if (g->delta > 0)
                snprintf(buf, sizeof buf, "x%-3d(+%d) %s %.0f%% %s", g->count, g->delta, g->label,
                         g->cpu_pct, g->name);
            else
                snprintf(buf, sizeof buf, "x%-3d %s %.0f%% %s", g->count, g->label, g->cpu_pct, g->name);
            text(x + 10 * ui, ty, ts, g->bad ? C_RED : C_LABEL, buf);
            ty += 16 * ui;
        }
        if (g_perf_tgroup_n > tlines) {
            snprintf(buf, sizeof buf, "+%d more groups", g_perf_tgroup_n - tlines);
            text(x + 10 * ui, ty, ts, C_DIM, buf);
        }
    }
}

static void draw_overlay(IDirect3DDevice9 *d, int at_present) {
    if (!g_visible) return;
    LARGE_INTEGER pt0;
    QueryPerformanceCounter(&pt0);
    IDirect3DSurface9 *target = NULL;
    if (at_present) {
        if (FAILED(IDirect3DDevice9_GetBackBuffer(d, 0, 0, D3DBACKBUFFER_TYPE_MONO, &target))) {
            perf_ovl_from(&pt0);
            return;
        }
    } else if (FAILED(IDirect3DDevice9_GetRenderTarget(d, 0, &target))) {
        perf_ovl_from(&pt0);
        return;
    }
    D3DSURFACE_DESC desc;
    IDirect3DSurface9_GetDesc(target, &desc);
    if (g_frames <= 1) say("first frame: %ux%u", desc.Width, desc.Height);
    ensure_texture(d);
    build((float)desc.Width, (float)desc.Height);
    draw_perf((float)desc.Width, (float)desc.Height);

    IDirect3DStateBlock9 *saved = NULL;
    if (FAILED(IDirect3DDevice9_CreateStateBlock(d, D3DSBT_ALL, &saved))) {
        perf_ovl_from(&pt0);
        IDirect3DSurface9_Release(target);
        return;
    }
    IDirect3DSurface9 *targets[4] = {0};
    for (DWORD i = 0; i < 4; i++) {
        if (FAILED(IDirect3DDevice9_GetRenderTarget(d, i, &targets[i]))) targets[i] = NULL;
        if (i) IDirect3DDevice9_SetRenderTarget(d, i, NULL);
    }
    IDirect3DSurface9 *depth = NULL;
    IDirect3DDevice9_GetDepthStencilSurface(d, &depth);
    D3DVIEWPORT9 viewport;
    IDirect3DDevice9_GetViewport(d, &viewport);
    RECT scissor;
    IDirect3DDevice9_GetScissorRect(d, &scissor);
    if (at_present) IDirect3DDevice9_SetRenderTarget(d, 0, target);
    IDirect3DDevice9_SetDepthStencilSurface(d, NULL);
    D3DVIEWPORT9 full = {0, 0, desc.Width, desc.Height, 0.0f, 1.0f};
    IDirect3DDevice9_SetViewport(d, &full);

    g_self_draw = 1;
    if (!at_present || SUCCEEDED(IDirect3DDevice9_BeginScene(d))) {
        setup_states(d);
        flush(d, L_WORLD, 0);
        flush(d, L_BG, 0);
        if (!draw_map_offscreen(d, target)) flush(d, L_MAP, 0);
        flush(d, L_FG, 0);
        flush(d, L_TEXT, 1);
        if (at_present) IDirect3DDevice9_EndScene(d);
    }
    g_self_draw = 0;

    for (DWORD i = 0; i < 4; i++) {
        if (i == 0 || targets[i]) IDirect3DDevice9_SetRenderTarget(d, i, targets[i]);
        if (targets[i]) IDirect3DSurface9_Release(targets[i]);
    }
    IDirect3DDevice9_SetDepthStencilSurface(d, depth);
    if (depth) IDirect3DSurface9_Release(depth);
    IDirect3DDevice9_SetViewport(d, &viewport);
    IDirect3DDevice9_SetScissorRect(d, &scissor);
    IDirect3DStateBlock9_Apply(saved);
    IDirect3DStateBlock9_Release(saved);
    IDirect3DSurface9_Release(target);
    perf_ovl_from(&pt0);
}

/* The login paste section lives in paste.c (kept separate: it only needs the
   helpers in overlay_internal.h). */
/* The tunnel-port redirect section lives in bindhook.c (kept separate: it only needs the
   helpers in overlay_internal.h). */
/* The boot intro skip section lives in boot.c (kept separate: it only needs the
   helpers in overlay_internal.h). */

/* ---- Auto-drive (F11) ------------------------------------------------------
   The game's own AI takeover, on demand: during scripted sequences (race
   intro, respawn, finish) the game puts the local human slot into mode 0x44
   (flags byte P+0x6C bits 2+6) and the input selector then picks the AI
   stream for it (docs/game-internals.md, "Who drives a car"). This hooks
   that selector (0xABA620, ret 4): while enabled, a locally controlled
   human slot (0x42, or already 0x44) is put into 0x44 with the game's own
   setter, its AI stream is fed from the frame exactly as cPlayerInput::
   Update feeds it, and the AI stream is returned. The per-frame manager
   (0xAB8640) undoes the mode between calls; reapplying it here, after the
   manager and before dispatch, is what makes it stick - a poke from
   Present would be overwritten by the next tick before it is read.
   The hook is installed and watching even with auto-drive off: entry
   flags with AI/Tracktivity set for your slot are the game's own
   takeover, latched above as g_ad_game_driving (grey on the HUD, and
   F11/steering locked until the game hands back). */
#define AD_SELECTOR 0x00ABA620u
#define AD_SET_AIMODE 0x78F6F0u /* (P) -> flags = 0x44 */
#define AD_HUMAN_POLL 0x00ABAE10u /* human stream vtable[2]: polls the devices into a sample */
/* The game's functions are __thiscall (this in ecx, callee-cleaned stack
   args), which this compiler's C mode will not spell; __fastcall is the
   same on the first argument (ecx) and leaves the rest on the stack, the
   extra edx just ignored. So these are declared __fastcall with a dummy
   second register argument they never use. */
typedef void *(__fastcall *AdSelectorFn)(void *holder, void *unused, void *frame);
typedef void (__fastcall *AdSetModeFn)(void *player, void *unused);
/* The human stream's poll, __thiscall (stream, dt, out) ret 8; the dt
   float bits travel in the first stack slot (the poll ignores it) */
typedef void (__fastcall *AdHumanPollFn)(void *stream, void *unused, int dt_bits, void *out);
static AdSelectorFn g_ad_orig;
static BYTE g_ad_saved[6];
static volatile LONG g_ad_inflight;
static int g_ad_state; /* 0 untried, 1 hooked, -1 unavailable */
static int g_ad_human_ok; /* the human poll's prologue matched (validated on hook) */
static BYTE g_ad_human_sample[0xC0]; /* scratch for one human poll (the hook runs on the tick thread) */
static LONG g_ad_last_btn_mask;

/* Dev bisect switch: `ad_merge = 0` in overlay.ini leaves the human-button
   merge out of the takeover (the piece that runs the game's own device
   poll on every tick). Live 2026-12-14: with the takeover on, the game's
   job system creates a worker pair every ~22 s and never reclaims it,
   ~1.5 cores of spin each, until the game deadlocks; this tells whether
   the poll is the part that starts the workers. */
static int ad_merge_on(void) {
    static int on = -1;
    if (on < 0) {
        char path[MAX_PATH];
        snprintf(path, sizeof path, "%s\\overlay.ini", g_dir);
        on = GetPrivateProfileIntA("overlay", "ad_merge", 1, path) != 0;
    }
    return on;
}

/* Dev bisect switch: `ad_orig = 1` in overlay.ini asks the game's own
   selector for the stream after the takeover has set the mode, instead of
   returning the AI stream ourselves. While auto-driving we bypass that
   function for your slot entirely, so whatever it sets up for an AI-driven
   car never runs; live 2026-12-14 the game then creates a worker pair every
   ~22 s that it never reclaims (and the world starts dropping geometry). */
static int ad_orig_on(void) {
    static int on = -1;
    if (on < 0) {
        char path[MAX_PATH];
        snprintf(path, sizeof path, "%s\\overlay.ini", g_dir);
        on = GetPrivateProfileIntA("overlay", "ad_orig", 0, path) != 0;
    }
    return on;
}

/* Dev bisect switches, same pattern:
   `ad_setmode = 0` skips the per-tick call into the game's AI-mode setter
   (the stream still switches by returning the AI stream ourselves);
   `ad_link = 0` skips writing the frame sample into the AI stream.
   Live 2026-12-14: the takeover makes the game's pool in the Stext
   section spawn a worker pair every ~22 s; the workers spin on the gate
   byte at 0x1E02668 waiting for a job slot (all ten slots read the
   0x66666666 "empty" magic at +0x24). These tell which takeover action
   starves that pool. */
static int ad_setmode_on(void) {
    static int on = -1;
    if (on < 0) {
        char path[MAX_PATH];
        snprintf(path, sizeof path, "%s\\overlay.ini", g_dir);
        on = GetPrivateProfileIntA("overlay", "ad_setmode", 1, path) != 0;
    }
    return on;
}

static int ad_link_on(void) {
    static int on = -1;
    if (on < 0) {
        char path[MAX_PATH];
        snprintf(path, sizeof path, "%s\\overlay.ini", g_dir);
        on = GetPrivateProfileIntA("overlay", "ad_link", 1, path) != 0;
    }
    return on;
}

static void *__fastcall ad_hook_selector(void *holder, void *unused, void *frame) {
    (void)unused;
    InterlockedIncrement(&g_ad_inflight);
    void *ret = NULL;
    if (holder) {
        DWORD player = word((DWORD)(UINT_PTR)holder + 0x18);
        BYTE flags = 0;
        /* Entry flags are the manager's decision for this tick, before
           we touch anything: AI (bits 2-3) or Tracktivity (bit 5) on a
           locally controlled slot here is the game's own takeover (in
           normal driving the manager rewrites 0x42 each tick, which our
           own application last pass does not survive). Latch it for
           your slot: the HUD shows it grey, and F11/steering are locked
           while it lasts. */
        if (player && peek(player + 0x6C, &flags, 1) && (LONG)player == g_ad_your_player)
            InterlockedExchange(&g_ad_game_driving,
                                !(flags & 0x10) && ((flags & 0x0C) || (flags & 0x20)) ? 1 : 0);
        if (player && ad_user_driving() && !(flags & 0x10) && (flags & 0x06) &&
            !(flags & 0x08) && !(flags & 0x20)) {
            /* Locally controlled human: 0x42, or 0x44 from our last pass. */
            if (ad_setmode_on())
                ((AdSetModeFn)(void *)(UINT_PTR)AD_SET_AIMODE)((void *)(UINT_PTR)player, NULL);
            DWORD ai = word((DWORD)(UINT_PTR)holder + 0x0C); /* the AI stream */
            DWORD src = frame ? word((DWORD)(UINT_PTR)frame + 4) : 0;
            if (ai && src && ad_link_on()) {
                __try {
                    DWORD link = src + 0x10;
                    g_memcpy((void *)(UINT_PTR)(ai + 8), &link, 4);
                } __except (EXCEPTION_EXECUTE_HANDLER) {
                }
            }
            /* The AI sample has no human buttons in it: the powerplay
               fire keys (and any other button) would never reach the
               game while the AI drives. Poll the human stream into a
               scratch sample (its own, device-native poll, so keyboard
               and pad alike) and OR its button fields into the AI
               sample, keeping the AI's axes untouched. The fields are
               the dwords the human poll writes as 0/1 buttons
               (+0x1C..+0x48, +0xA8..+0xB4) plus the byte at +0xBC
               (the global-derived +0xB8 is left alone). */
            if (g_ad_human_ok && ad_merge_on() && ai && src) {
                DWORD human = word((DWORD)(UINT_PTR)holder + 0x08);
                DWORD sample = src + 0x10;
                if (human) {
                    static const BYTE btn_offs[] = {0x1C, 0x20, 0x30, 0x38, 0x3C, 0x40,
                                                    0x44, 0x48, 0xA8, 0xAC, 0xB0, 0xB4};
                    DWORD mask = 0;
                    int i;
                    memset(g_ad_human_sample, 0, sizeof g_ad_human_sample);
                    *(DWORD *)(UINT_PTR)(human + 4) = word((DWORD)(UINT_PTR)holder + 0x20);
                    __try {
                        ((AdHumanPollFn)(void *)(UINT_PTR)AD_HUMAN_POLL)(
                            (void *)(UINT_PTR)human, NULL, 0, g_ad_human_sample);
                    } __except (EXCEPTION_EXECUTE_HANDLER) {
                        g_ad_human_ok = 0;
                        say("auto-drive: human poll faulted; button merge disabled");
                    }
                    if (g_ad_human_ok) {
                        for (i = 0; i < (int)(sizeof btn_offs / sizeof btn_offs[0]); i++) {
                            DWORD v = *(DWORD *)(g_ad_human_sample + btn_offs[i]);
                            if (v) {
                                mask |= 1u << i;
                                *(DWORD *)(UINT_PTR)(sample + btn_offs[i]) |= v;
                            }
                        }
                        if (g_ad_human_sample[0xBC]) {
                            mask |= 1u << 12;
                            *(BYTE *)(UINT_PTR)(sample + 0xBC) |= g_ad_human_sample[0xBC];
                        }
                        if ((LONG)mask != g_ad_last_btn_mask) {
                            g_ad_last_btn_mask = (LONG)mask;
                            if (mask)
                                say("auto-drive: human button fields merged, mask 0x%03lx "
                                    "(bits: +1C +20 +30 +38 +3C +40 +44 +48 +A8 +AC +B0 +B4 +BC)",
                                    (unsigned long)mask);
                        }
                    }
                }
            }
            ret = ai ? (void *)(UINT_PTR)ai : NULL;
        }
    }
    if (ret && ad_orig_on()) {
        void *orig = g_ad_orig(holder, NULL, frame);
        if (orig) ret = orig;
    }
    if (!ret) ret = g_ad_orig(holder, NULL, frame);
    InterlockedDecrement(&g_ad_inflight);
    return ret;
}

static void maybe_hook_autodrive(void) {
    /* push esi; mov esi,ecx; mov ecx,[esi+0x18] - the selector's prologue */
    static const BYTE want[6] = {0x56, 0x8B, 0xF1, 0x8B, 0x4E, 0x18};
    BYTE got[6] = {0};
    BYTE *fn = (BYTE *)(UINT_PTR)AD_SELECTOR;
    if (g_ad_state) return;
    say("auto-drive: switches ad_merge=%d ad_orig=%d ad_setmode=%d ad_link=%d", ad_merge_on(),
        ad_orig_on(), ad_setmode_on(), ad_link_on());
    /* Dev bisect switch: `ad_hook = 0` leaves the selector unpatched (the
       hook function then never runs). Live 2026-12-14: the current build
       makes the game's pool spawn spinning worker pairs in a Downtown
       race even with auto-drive off and every takeover sub-action ruled
       out; the same race with no overlay at all stays clean. */
    {
        char path[MAX_PATH];
        snprintf(path, sizeof path, "%s\\overlay.ini", g_dir);
        if (!GetPrivateProfileIntA("overlay", "ad_hook", 1, path)) {
            g_ad_state = -1;
            say("auto-drive: selector left unpatched (ad_hook=0)");
            return;
        }
    }
    if (!peek(AD_SELECTOR, got, 6) || memcmp(got, want, 6)) {
        g_ad_state = -1;
        say("auto-drive: selector at %p starts %02x %02x %02x %02x %02x %02x: unavailable", fn,
            got[0], got[1], got[2], got[3], got[4], got[5]);
        return;
    }
    {
        static const BYTE hwant[4] = {0x51, 0x56, 0x8B, 0xF1}; /* push ecx; push esi; mov esi,ecx */
        BYTE hgot[4] = {0};
        if (peek(AD_HUMAN_POLL, hgot, sizeof hgot) && !memcmp(hgot, hwant, sizeof hwant))
            g_ad_human_ok = 1;
        else
            say("auto-drive: human poll at %p does not match: button merge unavailable",
                (void *)(UINT_PTR)AD_HUMAN_POLL);
    }
    BYTE *tramp = VirtualAlloc(NULL, 32, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!tramp) {
        g_ad_state = -1;
        say("auto-drive: trampoline allocation failed");
        return;
    }
    memcpy(tramp, want, 6);
    tramp[6] = 0xE9;
    *(LONG *)(tramp + 7) = (LONG)(fn + 6 - (tramp + 11));
    g_ad_orig = (AdSelectorFn)tramp;
    DWORD old;
    if (!VirtualProtect(fn, 6, PAGE_EXECUTE_READWRITE, &old)) {
        g_ad_state = -1;
        say("auto-drive: cannot patch the selector");
        return;
    }
    memcpy(g_ad_saved, fn, 6);
    fn[0] = 0xE9;
    *(LONG *)(fn + 1) = (LONG)((BYTE *)ad_hook_selector - (fn + 5));
    fn[5] = 0x90;
    VirtualProtect(fn, 6, old, &old);
    FlushInstructionCache(GetCurrentProcess(), fn, 6);
    g_ad_state = 1;
    say("auto-drive: hooked the input selector at %p (F11 toggles)", fn);
}

#ifdef OVERLAY_DEV
/* Route-switch prompt signal (development builds only): the rotating-arrow
   hexagon is a cHud2DPPHighlight element in the PowerPlayIcons Scaleform
   movie. Each pooled instance stores the shown command index at +0x3C
   (13 = none; Show at 0x55DFC0): 2..5 are the four ShowRouteChanger*
   directions, and the route prompt's key at +0x24 stays -1 (car-targeted
   icons such as ForwardFire carry the car index there instead). Checked
   live 2026-12-14: at 15:22:42 the tutorial text entry (id 96, "PRESS
   RShift TO SWITCH ROUTES *ROUTE_PP*") appeared in the same moment an
   instance went 13->5 with +0x24=-1, and the manual switch fired while
   it stayed up; the text is tutorial-only, the hexagon is not. Instances
   are found once by scanning private COMMIT regions for their static
   command-name pointers; no code is patched, so the show-message hook
   that made SecuROM spawn worker pairs is gone. Route switch is an L2
   powerplay; RCtrl (L1) would fire the wrong thing. */
#define PP_NAME0 0xBCF260u       /* TriggerBluePulse, at instance+0x4C */
#define PP_NAME1 0xBCF250u       /* TriggerRedPulse, +0x74 */
#define PP_NAME_ROUTE_A 0xBCF1D8u /* ShowRouteChangerForwardLeft, +0x164 */
#define PP_NAME_ROUTE_B 0xBCF17Cu /* ShowRouteChangerLeftForward, +0x1DC */
static DWORD g_pp_inst[16];
static int g_pp_count;
static DWORD g_pp_scan_at;

static void scan_pp_instances(void) {
    MEMORY_BASIC_INFORMATION mbi;
    BYTE *addr = NULL;
    DWORD buf[4096];
    g_pp_count = 0;
    while (g_pp_count < 16 &&
           VirtualQueryEx(GetCurrentProcess(), addr, &mbi, sizeof mbi)) {
        BYTE *base = (BYTE *)mbi.BaseAddress;
        BYTE *end = base + mbi.RegionSize;
        if (mbi.State == MEM_COMMIT && mbi.Type == MEM_PRIVATE &&
            !(mbi.Protect & PAGE_GUARD) && (mbi.Protect & 0xFF) != PAGE_NOACCESS) {
            SIZE_T len = (SIZE_T)(end - base);
            for (SIZE_T off = 0; off + 4 <= len && g_pp_count < 16; off += sizeof buf) {
                SIZE_T want = len - off < sizeof buf ? len - off : sizeof buf;
                SIZE_T got = read_mem((DWORD)(UINT_PTR)(base + off), buf, want);
                size_t cnt = got / 4;
                for (size_t k = 0; k < cnt && g_pp_count < 16; k++) {
                    if (buf[k] != PP_NAME0) continue;
                    DWORD p = (DWORD)(UINT_PTR)(base + off + 4 * k);
                    BYTE *inst = (BYTE *)(UINT_PTR)(p - 0x4C);
                    if (inst < base || inst + 0x1E0 > end) continue;
                    DWORD v = 0;
                    if (peek((DWORD)(UINT_PTR)(inst + 0x74), &v, 4) && v == PP_NAME1 &&
                        peek((DWORD)(UINT_PTR)(inst + 0x164), &v, 4) && v == PP_NAME_ROUTE_A &&
                        peek((DWORD)(UINT_PTR)(inst + 0x1DC), &v, 4) && v == PP_NAME_ROUTE_B)
                        g_pp_inst[g_pp_count++] = (DWORD)(UINT_PTR)inst;
                }
            }
        }
        if (end <= addr) break;
        addr = end;
    }
    say("dev: PPHighlight instances found: %d", g_pp_count);
}

/* Route hexagon command index (2..5) shown for the player, or 0. */
static int route_hexagon_idx(void) {
    DWORD now = GetTickCount();
    int i;
    if (!g_pp_count && (LONG)(now - g_pp_scan_at) > 5000) {
        g_pp_scan_at = now;
        scan_pp_instances();
    }
    for (i = 0; i < g_pp_count; i++) {
        DWORD inst = g_pp_inst[i], idx, key, name0;
        BYTE active = 0;
        if (!peek(inst + 0x4C, &name0, 4) || name0 != PP_NAME0) continue; /* stale */
        if (!peek(inst + 0x3C, &idx, 4) || idx < 2 || idx > 5) continue;
        if (!peek(inst + 0x24, &key, 4) || key != 0xFFFFFFFFu) continue;
        if (!peek(inst + 0x1C, &active, 1) || !active) continue;
        return (int)idx;
    }
    return 0;
}
#endif

/* ---- Cursor outside races --------------------------------------------------
   The game's mouse handling acquires in menus too (acquire at 0x40D480:
   ShowCursor(0) twice, SetCapture, SetCursorPos(window centre); read at
   0x40D540 recentres every call and reports the delta). Checked live
   2026-12-13 in car select: the cursor sat hidden at the centre, a
   SetCursorPos to the second monitor was undone within a frame, and a
   click there hit the game - there is no way to click away, and capture
   keeps the mouse the game's. Hooking its user32 IAT slots while no race
   is being driven (ad_in_race_now: the ESC pause menu counts as a menu,
   online too, where the race runs on behind it) swallows the capture,
   the hide and the recentre (GetCursorPos then answers centre + the
   real movement since the last recentre, so menu mouse motion is still
   delivered exactly once) and the cursor is a normal cursor again; in a
   race being driven everything passes through untouched.
   `free_cursor = 0` in overlay.ini turns this off. There is no
   SetForegroundWindow in the game; the other half of "stealing focus"
   was cover_monitor re-topping the window on every device reset, which
   it no longer does - the window only retakes the front when a race
   starts (focus_game_window below). */
typedef BOOL(WINAPI *AdSetCursorPosFn)(int, int);
typedef BOOL(WINAPI *AdGetCursorPosFn)(POINT *);
typedef int(WINAPI *AdShowCursorFn)(BOOL);
typedef HWND(WINAPI *AdSetCaptureFn)(HWND);
static AdSetCursorPosFn g_scpos_orig;
static AdGetCursorPosFn g_gcpos_orig;
static AdShowCursorFn g_showcursor_orig;
static AdSetCaptureFn g_setcapture_orig;
static void *g_cursor_slots[4], *g_cursor_saved[4];
static volatile LONG g_cursor_inflight;
static int g_cursor_virt, g_cursor_count; /* virtualised recentre state; the
                                             game's real ShowCursor counter */
static POINT g_cursor_base, g_cursor_real0;

static BOOL WINAPI ad_set_cursor_pos(int x, int y) {
    BOOL ret;
    InterlockedIncrement(&g_cursor_inflight);
    if (ad_in_race_now()) {
        g_cursor_virt = 0;
        ret = g_scpos_orig ? g_scpos_orig(x, y) : TRUE;
    } else {
        POINT real;
        g_cursor_base.x = x, g_cursor_base.y = y;
        g_cursor_real0 = (g_gcpos_orig && g_gcpos_orig(&real)) ? real : g_cursor_base;
        g_cursor_virt = 1; /* swallowed: the real cursor stays where the user put it */
        ret = TRUE;
    }
    InterlockedDecrement(&g_cursor_inflight);
    return ret;
}
static BOOL WINAPI ad_get_cursor_pos(POINT *p) {
    BOOL ret;
    InterlockedIncrement(&g_cursor_inflight);
    if (ad_in_race_now()) {
        g_cursor_virt = 0;
        ret = g_gcpos_orig ? g_gcpos_orig(p) : FALSE;
    } else if (g_cursor_virt && g_gcpos_orig && p) {
        POINT real;
        ret = g_gcpos_orig(&real);
        if (ret) /* centre plus the movement since the last recentre */
            p->x = g_cursor_base.x + (real.x - g_cursor_real0.x),
            p->y = g_cursor_base.y + (real.y - g_cursor_real0.y);
    } else
        ret = g_gcpos_orig ? g_gcpos_orig(p) : FALSE;
    InterlockedDecrement(&g_cursor_inflight);
    return ret;
}
static int WINAPI ad_show_cursor(BOOL show) {
    int ret;
    InterlockedIncrement(&g_cursor_inflight);
    if (ad_in_race_now()) {
        ret = g_showcursor_orig ? g_showcursor_orig(show) : g_cursor_count;
        g_cursor_count = ret;
    } else if (!show)
        ret = g_cursor_count; /* never hide outside a race */
    else if (g_cursor_count < 0 && g_showcursor_orig)
        ret = g_cursor_count = g_showcursor_orig(TRUE); /* uncover a race hide */
    else
        ret = g_cursor_count; /* don't accumulate the menu release's +1s */
    InterlockedDecrement(&g_cursor_inflight);
    return ret;
}
static HWND WINAPI ad_set_capture(HWND h) {
    HWND ret;
    InterlockedIncrement(&g_cursor_inflight);
    ret = ad_in_race_now() ? (g_setcapture_orig ? g_setcapture_orig(h) : h) : h;
    InterlockedDecrement(&g_cursor_inflight);
    return ret;
}

static void maybe_hook_cursor(void) {
    static const char *const names[4] = {"GetCursorPos", "SetCursorPos", "ShowCursor", "SetCapture"};
    static void *const hooks[4] = {(void *)ad_get_cursor_pos, (void *)ad_set_cursor_pos,
                                   (void *)ad_show_cursor, (void *)ad_set_capture};
    static int tried, patched;
    int cursor_mask;
    BYTE *base;
    IMAGE_DOS_HEADER *dos;
    IMAGE_NT_HEADERS *nt;
    IMAGE_IMPORT_DESCRIPTOR *desc;
    if (tried) return;
    tried = 1;
    {
        char path[MAX_PATH];
        snprintf(path, sizeof path, "%s\\overlay.ini", g_dir);
        if (!GetPrivateProfileIntA("overlay", "free_cursor", 1, path)) {
            say("cursor: free_cursor = 0, the game keeps its menu cursor lock");
            return;
        }
    }
    {
        char path[MAX_PATH];
        snprintf(path, sizeof path, "%s\\overlay.ini", g_dir);
        /* Bisect aid: bit k keeps names[k] hooked (1 GetCursorPos, 2 SetCursorPos,
           4 ShowCursor, 8 SetCapture). */
        cursor_mask = GetPrivateProfileIntA("overlay", "cursor_mask", 15, path);
        say("cursor: import mask %d", cursor_mask);
    }
    base = (BYTE *)GetModuleHandleA(NULL);
    dos = (IMAGE_DOS_HEADER *)base;
    if (!base || dos->e_magic != IMAGE_DOS_SIGNATURE) return;
    nt = (IMAGE_NT_HEADERS *)(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return;
    desc = (IMAGE_IMPORT_DESCRIPTOR *)(base +
        nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT].VirtualAddress);
    for (; desc->Name; desc++) {
        IMAGE_THUNK_DATA *ft, *ot;
        int k;
        if (_stricmp((const char *)base + desc->Name, "user32.dll") || !desc->FirstThunk ||
            !desc->OriginalFirstThunk)
            continue;
        ft = (IMAGE_THUNK_DATA *)(base + desc->FirstThunk);
        ot = (IMAGE_THUNK_DATA *)(base + desc->OriginalFirstThunk);
        for (; ft->u1.Function; ft++, ot++) {
            const char *name;
            if (ot->u1.Ordinal & IMAGE_ORDINAL_FLAG) continue;
            name = (const char *)base + ot->u1.AddressOfData + 2; /* skip the hint */
            for (k = 0; k < 4; k++) {
                DWORD old;
                if (!(cursor_mask & (1 << k)) || strcmp(name, names[k]) || g_cursor_slots[k] ||
                    ft->u1.Function == (UINT_PTR)hooks[k])
                    continue;
                if (!VirtualProtect(&ft->u1.Function, sizeof ft->u1.Function, PAGE_READWRITE, &old))
                    continue;
                g_cursor_slots[k] = &ft->u1.Function;
                g_cursor_saved[k] = (void *)ft->u1.Function;
                ft->u1.Function = (UINT_PTR)hooks[k];
                VirtualProtect(&ft->u1.Function, sizeof ft->u1.Function, old, &old);
                patched++;
                say("cursor: hooked %s outside races", names[k]);
            }
        }
    }
    if (!patched) {
        say("cursor: no user32 cursor imports found; the menu lock stays");
        return;
    }
    /* Point each original at the slot we replaced (they are the game's). */
    g_gcpos_orig = (AdGetCursorPosFn)g_cursor_saved[0];
    g_scpos_orig = (AdSetCursorPosFn)g_cursor_saved[1];
    g_showcursor_orig = (AdShowCursorFn)g_cursor_saved[2];
    g_setcapture_orig = (AdSetCaptureFn)g_cursor_saved[3];
    /* Normalise the game's real cursor counter to visible (0): it may
       have acquired before this hook (a hot injection mid-menu). */
    if (g_showcursor_orig) {
        int v = g_showcursor_orig(TRUE), guard = 0;
        while (v < 0 && guard++ < 20) v = g_showcursor_orig(TRUE);
        while (v > 0 && guard++ < 40) v = g_showcursor_orig(FALSE);
        g_cursor_count = v;
    }
}

/* The game window's handle (its largest visible window), for the
   race-start raise below. */
static HWND g_game_window;
static LONG g_game_window_area;
static BOOL CALLBACK find_game_window_cb(HWND w, LPARAM unused) {
    DWORD pid = 0;
    RECT r;
    LONG area;
    (void)unused;
    GetWindowThreadProcessId(w, &pid);
    if (pid != GetCurrentProcessId() || !IsWindowVisible(w) || !GetWindowRect(w, &r)) return TRUE;
    area = (LONG)(r.right - r.left) * (r.bottom - r.top);
    if (area > g_game_window_area) g_game_window_area = area, g_game_window = w;
    return TRUE;
}
static HWND game_window(void) {
    g_game_window = NULL, g_game_window_area = 0;
    EnumWindows(find_game_window_cb, 0);
    return g_game_window;
}
/* Idle cursor over the game window: with the menu lock gone the cursor
   is a normal visible cursor everywhere, so park it fat-fingered over
   the game and it hides itself after a few seconds still, and reappears
   the moment it moves or the game loses focus. In a race the game hides
   and recentres it itself, so this never manages the cursor there (its
   own ShowCursor counter is resynced by the hook's racing branch). */
static int cursor_idle_ms(void) {
    static int ms = -1;
    if (ms < 0) {
        char path[MAX_PATH];
        snprintf(path, sizeof path, "%s\\overlay.ini", g_dir);
        ms = GetPrivateProfileIntA("overlay", "cursor_idle_ms", 2000, path);
        if (ms < 0 || ms > 60000) ms = 2000;
        say("cursor: idle-hide over the game window after %d ms (0 = off)", ms);
    }
    return ms;
}
static HWND g_idle_window;
static RECT g_idle_rect;
static int cursor_over_game(const POINT *p) {
    if (!g_idle_window || !IsWindow(g_idle_window)) {
        g_idle_window = game_window();
        if (!g_idle_window) return 0;
    }
    return GetWindowRect(g_idle_window, &g_idle_rect) && PtInRect(&g_idle_rect, *p);
}
/* Show/hide the real cursor until its counter actually flips (another
   tenant of this process, Steam's overlay, adjusts it untracked). */
static void cursor_hide_real(void) {
    int v, guard = 0;
    do
        v = ShowCursor(FALSE);
    while (v >= 0 && ++guard < 4);
    g_cursor_count = v;
}
static void cursor_show_real(void) {
    int v, guard = 0;
    do
        v = ShowCursor(TRUE);
    while (v < 0 && ++guard < 4);
    g_cursor_count = v;
}

static void cursor_idle_drive(int racing) {
    static POINT last_pos;
    static DWORD last_move;
    static int have_pos, idle_hidden, idle_shown, was_over, entry_done;
    POINT pos;
    DWORD now = GetTickCount();
    int idle_ms = cursor_idle_ms();
    if (!GetCursorPos(&pos)) return;
    if (racing || !idle_ms) { /* the game manages the cursor in a race */
        last_pos = pos, last_move = now, have_pos = 1, idle_hidden = 0;
        was_over = cursor_over_game(&pos); /* geometry only, not focus */
        return;
    }
    if (!game_has_focus()) {
        if (idle_hidden && !idle_shown) {
            cursor_show_real();
            idle_shown = 1;
        }
        idle_hidden = 0, last_pos = pos, last_move = now, have_pos = 1;
        was_over = cursor_over_game(&pos);
        return;
    }
    {
        int over = cursor_over_game(&pos);
        if (over && !entry_done) {
            CURSORINFO ci0;
            entry_done = 1;
            ci0.cbSize = sizeof ci0;
            if (!idle_hidden && GetCursorInfo(&ci0) && (ci0.flags & CURSOR_SHOWING)) {
                /* First focused frame over the window this launch: a
                   visible cursor parked here (centre included) starts
                   hidden. Later entries hide only on a real boundary
                   crossing, so regaining focus never hides instantly. */
                cursor_hide_real();
                say("cursor: move into the game window, starting hidden (count %d)", (int)g_cursor_count);
                idle_hidden = 1, idle_shown = 0, last_pos = pos, last_move = now, have_pos = 1, was_over = 1;
                return;
            }
        }
        if (!have_pos || pos.x != last_pos.x || pos.y != last_pos.y) {
            CURSORINFO ci;
            int hidden;
            ci.cbSize = sizeof ci;
            hidden = GetCursorInfo(&ci) && !(ci.flags & CURSOR_SHOWING);
            /* Back to the window's centre counts as a move like any
               other (the game warps it there at transitions): it resets
               the idle timer below and shows a hidden cursor again. A
               cursor that is already visible and parked at the centre
               on entry (the game warps it there before the hooks land,
               at startup) is not that case: it hides like any other
               first entry, below. */
            int at_centre = over && pos.x == (g_idle_rect.left + g_idle_rect.right) / 2 &&
                            pos.y == (g_idle_rect.top + g_idle_rect.bottom) / 2;
            if (over && !was_over && (!at_centre || (!idle_hidden && !hidden))) {
                /* First move into the game window (or starting already
                   over it): the cursor starts off hidden. Further moves
                   inside show it again (below, from the next move on). */
                if (!idle_hidden) cursor_hide_real();
                say("cursor: move into the game window, starting hidden (count %d)", (int)g_cursor_count);
                idle_hidden = 1, idle_shown = 0;
            } else if ((idle_hidden || hidden) && !idle_shown) {
                cursor_show_real(); /* moving again: show it */
                say("cursor: move shows cursor (count %d)", (int)g_cursor_count);
                idle_shown = 1, idle_hidden = 0;
            }
            if (!hidden && !idle_hidden) idle_shown = 0;
            if (!over) idle_hidden = 0; /* moved out: the show above stands */
            was_over = over, last_pos = pos, last_move = now, have_pos = 1;
            return;
        }
        was_over = over;
        if (!idle_hidden && now - last_move >= (DWORD)idle_ms && over) {
            cursor_hide_real();
            say("cursor: idle-hide over the game window (count %d)", (int)g_cursor_count);
            idle_hidden = 1, idle_shown = 0;
        }
    }
}

/* Focus edges, logged from the frame loop: an alt-tab in and out is the
   one thing the cursor logic and (suspected) the game's job system react
   to, and it leaves no other trace in the log. */
static void focus_log(void) {
    static int was = -1;
    int now = game_has_focus();
    if (now != was) {
        say(now ? "focus: the game window gained focus" : "focus: the game window lost focus");
        was = now;
    }
}

/* Bring the game to the front: at the start countdown's 5 s mark and again
   when a race starts. A background process's SetForegroundWindow is
   refused, hence the attach to the foreground thread's input queue. */
void focus_game_window(const char *why) {
    HWND w = game_window(), fg;
    DWORD fg_tid, my_tid;
    BOOL attached = FALSE;
    if (!w) return;
    fg = GetForegroundWindow();
    if (fg == w) {
        SetWindowPos(w, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        return;
    }
    fg_tid = fg ? GetWindowThreadProcessId(fg, NULL) : 0;
    my_tid = GetCurrentThreadId();
    if (fg_tid && fg_tid != my_tid) attached = AttachThreadInput(fg_tid, my_tid, TRUE);
    SetWindowPos(w, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE);
    SetForegroundWindow(w);
    if (attached) AttachThreadInput(fg_tid, my_tid, FALSE);
    say("%s: game window brought to front", why);
}

/* Dev bisect switch: `hooks = 0` in overlay.ini skips every install-time
   hook (bind, boot/XInput exports, the input selector, the cursor hook)
   while leaving the Present/render path in place. Live
   2026-12-14: the current build makes the game's pool spawn spinning
   worker pairs in a Downtown race with auto-drive off, the car
   stationary, and the thread hook, crash filter and selector patch
   already ruled out one by one; the same race with no overlay at all
   stays clean. This splits the remaining surface. */
/* Per-hook refinements of the same switch (bindhook/boothook/cursorhook
   defaulting on, each ANDed with `hooks`): bit mask 1=bind, 2=boot+xinput,
   8=cursor (4 was the route-prompt hook, now removed). Live 2026-12-14
   bisect (Downtown race, one variable at a time): patching the HUD
   show-message function alone made the game's pool spawn a spinning
   worker pair every ~22 s, first pair +465 s after load, until the world
   drops geometry and the game hangs on exit; every other hook (and the
   whole overlay with the route hook off, auto-drive included) stayed
   clean. F9 route switch now polls PPHighlight instances instead (see
   route_hexagon_idx), so no route hook exists any more; release builds
   never had it. */
#define HOOK_BIND 1
#define HOOK_BOOT 2
#define HOOK_CURSOR 8
static int hook_mask(void) {
    static int mask = -1;
    if (mask < 0) {
        char path[MAX_PATH];
        snprintf(path, sizeof path, "%s\\overlay.ini", g_dir);
        mask = 0;
        if (GetPrivateProfileIntA("overlay", "hooks", 1, path)) {
            if (GetPrivateProfileIntA("overlay", "bindhook", 1, path)) mask |= HOOK_BIND;
            if (GetPrivateProfileIntA("overlay", "boothook", 1, path)) mask |= HOOK_BOOT;
            /* Live 2026-12-14 bisect on Wine/Proton (ThinkPad and VM2): patching
               any one of the game's user32 cursor imports (GetCursorPos alone,
               SetCursorPos alone) makes the game fault on a null read in its own
               code ~3 minutes in, after the boot playlist; mask 0 (hook code
               loaded, nothing patched) and every other hook stay clean. Default
               the cursor hook off under Wine; cursorhook=1 forces it on. */
            HMODULE nt = GetModuleHandleA("ntdll.dll");
            int wine = nt && GetProcAddress(nt, "wine_get_version") != NULL;
            if (GetPrivateProfileIntA("overlay", "cursorhook", wine ? 0 : 1, path)) mask |= HOOK_CURSOR;
        }
        say("hooks: mask bind=%d boot=%d cursor=%d", !!(mask & HOOK_BIND),
            !!(mask & HOOK_BOOT), !!(mask & HOOK_CURSOR));
    }
    return mask;
}

static void overlay(IDirect3DDevice9 *d) {
    int mask = hook_mask();
    /* Once: F8 has the last word for the rest of the run. */
    static int hud_read;
    if (!hud_read) {
        char path[MAX_PATH];
        hud_read = 1;
        snprintf(path, sizeof path, "%s\\overlay.ini", g_dir);
        g_visible = GetPrivateProfileIntA("overlay", "hud", 1, path) != 0;
        if (!g_visible) say("HUD hidden (hud=0 in overlay.ini; F8 shows it)");
    }
    if (mask & HOOK_BIND) {
        maybe_hook_bind();
        maybe_hook_resolve();
    }
    maybe_hook_mapfeed();
    maybe_hook_gamelog();
    if (mask & HOOK_BOOT) {
        maybe_boot_start();
        maybe_hook_xinput();
    }
    maybe_hook_autodrive();
    if (mask & HOOK_CURSOR) maybe_hook_cursor();
    countdown_watch_install();
    paste_drive();
#ifdef OVERLAY_DEV
    keys_drive();
#endif
    { /* Log the game's own takeover edges (the hook latches its entry
         flags; see ad_hook_selector). */
        static int game_was;
        int game_now = g_ad_game_driving;
        if (game_now != game_was) {
            say("auto-drive: %s", game_now ? "the game is driving your car (grey)"
                                           : "the game handed your car back");
            game_was = game_now;
        }
    }
    /* Released builds: an online race turns a persisted auto-drive off
       for good (the hook already refuses to engage here). F11 in the
       menu before the race cannot revive it mid-race either (below). */
    if (g_autodrive && ad_online_blocked() && race_active_now()) {
        char path[MAX_PATH];
        g_autodrive = 0;
        snprintf(path, sizeof path, "%s\\overlay.ini", g_dir);
        WritePrivateProfileStringA("overlay", "autodrive", "0", path);
        say("auto-drive off: released builds do not drive online");
        ad_notice_danger("AUTO-DRIVE OFF (ONLINE)");
    }
    /* The moments the game window may retake the front: the start
       countdown's 5 s mark, and then the race starting (its input capture
       resumes with it). Loads, resets and menus never raise it (see
       cover_monitor). */
    {
        static int race_was_active;
        int race_now = ad_in_race_now();
        if (countdown_focus_take()) focus_game_window("start countdown 5");
        if (race_now && !race_was_active) {
            focus_game_window("race start");
            countdown_watch_race_start();
        }
        race_was_active = race_now;
        cursor_idle_drive(race_now);
        focus_log();
    }
    if (game_has_focus()) {
        if (key_pressed(VK_F8)) g_visible = !g_visible;
        if (key_pressed(VK_F7)) {
            char path[MAX_PATH];
            g_mph = !g_mph;
            snprintf(path, sizeof path, "%s\\overlay.ini", g_dir);
            WritePrivateProfileStringA("overlay", "units", g_mph ? "mph" : "kmh", path);
        }
        if (key_pressed(VK_F10)) g_debug = !g_debug;
        if (key_pressed(VK_F11)) {
            if (g_ad_game_driving) {
                /* Locked: the game is driving, so there is nothing of
                   ours to switch off (or on) until it hands back. */
                say("auto-drive: F11 locked while the game is driving");
                ad_notice("LOCKED: GAME IS DRIVING");
            } else if (!g_autodrive && ad_online_blocked() && race_active_now()) {
                say("auto-drive: refused online in a released build");
                ad_notice_danger("AUTO-DRIVE UNAVAILABLE ONLINE");
            } else {
                char path[MAX_PATH];
                g_autodrive = !g_autodrive;
                snprintf(path, sizeof path, "%s\\overlay.ini", g_dir);
                WritePrivateProfileStringA("overlay", "autodrive", g_autodrive ? "1" : "0", path);
                say("auto-drive %s (F11)", g_autodrive ? "on" : "off");
                if (g_autodrive) g_ad_anim_t0 = GetTickCount(); /* ring sweeps in */
                ad_notice_toggle(g_autodrive ? "AUTO-DRIVE ON" : "AUTO-DRIVE OFF");
            }
        }
#ifdef OVERLAY_DEV
        { /* Dev only, no HUD prompt (documented in the README's dev
             section): F9 toggles auto route switch. Route switch is an
             L2 powerplay, so this taps RShift only (RCtrl is L1 and
             would fire the wrong powerplay) - and only while the route
             hexagon is actually up: route_hexagon_idx polls the
             PPHighlight instances for a ShowRouteChanger index with
             key -1. Taps once on the rising edge, then every 1.5 s
             while still up (a retry if the power level was not ready;
             the spacing avoids toggling back after a successful
             switch, which hides the hexagon about a second later).
             Pulses are synthetic, so the game's device poll sees them -
             manual driving directly, and under auto-drive through the
             button merge in ad_hook_selector (RShift is sample +0xBC).
             The game fires the switch when the prompt is up and the
             power level is ready; the section flips it causes show in
             the log via note_section. */
            static int route_auto;
            static DWORD route_next, route_up_at;
            static int route_was_up;
            DWORD now = GetTickCount();
            /* Watched in every race, so the log says when a route change
               could have been fired; only F9 fires it. */
            int pp_idx = ad_in_race_now() ? route_hexagon_idx() : 0;
            int prompt_up = pp_idx != 0;
            if (prompt_up && !route_was_up) {
                say("dev: route-switch prompt shown (pp idx %d)", pp_idx);
                route_next = now;
            }
            if (!prompt_up && route_was_up) say("dev: route-switch prompt gone");
            route_was_up = prompt_up;
            if (key_pressed(VK_F9)) {
                route_auto = !route_auto;
                if (route_up_at) keybd_event(VK_RSHIFT, 0, KEYEVENTF_KEYUP, 0);
                route_up_at = 0;
                route_next = now;
                say("dev: auto route switch %s (F9)", route_auto ? "on" : "off");
            }
            if (route_auto) {
                if (route_up_at) {
                    if ((LONG)(now - route_up_at) >= 0) {
                        keybd_event(VK_RSHIFT, 0, KEYEVENTF_KEYUP, 0);
                        route_up_at = 0;
                        route_next = now + 1320; /* next tap 1.5 s after the last keydown */
                    }
                } else if (prompt_up && (LONG)(now - route_next) >= 0) {
                    keybd_event(VK_RSHIFT, 0, 0, 0);
                    route_up_at = now + 180;
                }
            }
        }
#endif
        if (g_autodrive && ad_in_race_now() && ad_steering_input()) {
            if (g_ad_game_driving) {
                /* Locked as with F11: steering does not take the car
                   from a takeover the game started. */
                ad_notice("LOCKED: GAME IS DRIVING");
            } else {
                char path[MAX_PATH];
                g_autodrive = 0;
                snprintf(path, sizeof path, "%s\\overlay.ini", g_dir);
                WritePrivateProfileStringA("overlay", "autodrive", "0", path);
                say("auto-drive off: steering input takes over (F11)");
                ad_notice_danger("AUTODRIVE DISENGAGED");
            }
        }
        if (!paste_in_progress() && key_pressed('V') && (GetAsyncKeyState(VK_CONTROL) & 0x8000) &&
            !race_active_now())
            paste_clipboard();
    }
    /* The throwaway device's vtable may not be the game's (fullscreen: it
       falls back to a reference device), so hook Reset on the device that
       presents. */
    if ((*(void ***)d)[16] != (void *)hook_reset) {
        hook_reset_slot(*(void ***)d);
        ui_install(d);
        say("hooked Reset on the game's device (vtable %p)", (void *)*(void ***)d);
    }
    if (g_frames++ % 30 == 1) read_settings();
    if (g_debug && g_frames % 30 == 1) perf_snapshot_threads();
    /* Until the pass block is found, look again often: the movie is
       rendered wrong in the meantime, so this wants to be short. */
    if (g_movie_size_ok && g_frames % (g_movie_pass ? 60 : 10) == 0) movie_patch_size();
    if (g_frames % 60 == 1) read_track_graph();
    /* Normally the frame's own draw, before the game's UI, has done it. A
       frame without that pass (a loading screen) draws here instead. */
    if (!g_hud_drawn) draw_overlay(d, 1);
    g_hud_drawn = 0;
    if (g_frames % 30 == 0) { /* the finished frame, for capture.bmp */
        IDirect3DSurface9 *bb = NULL;
        if (SUCCEEDED(IDirect3DDevice9_GetBackBuffer(d, 0, 0, D3DBACKBUFFER_TYPE_MONO, &bb))) {
            D3DSURFACE_DESC desc;
            IDirect3DSurface9_GetDesc(bb, &desc);
            capture(d, bb, &desc);
            IDirect3DSurface9_Release(bb);
        }
    }
}

/* ---- Borderless window ------------------------------------------------------

   The game has no windowed mode, and in exclusive fullscreen an alt-tab
   loses its device and often freezes it for good, with or without the
   overlay (seen 2026-12-08). With `borderless = 1` in overlay.ini (the
   default), a fullscreen device the game asks for is made windowed at the
   same resolution, and its window a borderless popup over its monitor:
   alt-tab is then an ordinary window switch and the device is never lost.
   Read once, when the game creates its device. */

static int g_borderless = -1; /* -1: not read yet */

static int borderless_wanted(void) {
    if (g_borderless < 0) {
        char path[MAX_PATH];
        snprintf(path, sizeof path, "%s\\overlay.ini", g_dir);
        g_borderless = GetPrivateProfileIntA("overlay", "borderless", 1, path) != 0;
        say("borderless window %s", g_borderless ? "on" : "off (borderless = 0)");
    }
    return g_borderless;
}

/* Turns a fullscreen request into a windowed one, in place. */
static int make_windowed(D3DPRESENT_PARAMETERS *pp) {
    if (!pp || pp->Windowed || !borderless_wanted()) return 0;
    pp->Windowed = TRUE;
    pp->FullScreen_RefreshRateInHz = 0;
    if (pp->PresentationInterval != D3DPRESENT_INTERVAL_IMMEDIATE)
        pp->PresentationInterval = D3DPRESENT_INTERVAL_ONE;
    return 1;
}

/* A borderless popup covering the window's monitor. */
static void cover_monitor(HWND window) {
    if (!window) return;
    MONITORINFO info;
    info.cbSize = sizeof info;
    if (!GetMonitorInfoA(MonitorFromWindow(window, MONITOR_DEFAULTTOPRIMARY), &info)) return;
    RECT r = info.rcMonitor;
    SetWindowLongA(window, GWL_STYLE, WS_POPUP | WS_VISIBLE);
    SetWindowLongA(window, GWL_EXSTYLE, GetWindowLongA(window, GWL_EXSTYLE) & ~(WS_EX_TOPMOST | WS_EX_WINDOWEDGE | WS_EX_CLIENTEDGE | WS_EX_DLGMODALFRAME));
    /* Neither HWND_TOP nor SWP_SHOWWINDOW: a reset (every load converts
       the game's fullscreen request) must size the window without
       raising it over, or reactivating it from, the app the player
       alt-tabbed to - otherwise no other app stays open above the game
       on this monitor. The game shows its own window. */
    SetWindowPos(window, NULL, r.left, r.top, r.right - r.left, r.bottom - r.top,
                 SWP_NOZORDER | SWP_FRAMECHANGED);
}

/* The last mode the device was created or reset to. A Reset to a different
   size is the player changing resolution: the game owns that path. */
static UINT g_bb_w, g_bb_h;

typedef HRESULT(WINAPI *CreateDeviceFn)(IDirect3D9 *, UINT, D3DDEVTYPE, HWND, DWORD,
                                        D3DPRESENT_PARAMETERS *, IDirect3DDevice9 **);
static CreateDeviceFn g_create_device;
static void **g_create_slot;

static HRESULT WINAPI hook_create_device(IDirect3D9 *d3d, UINT adapter, D3DDEVTYPE type, HWND focus,
                                         DWORD flags, D3DPRESENT_PARAMETERS *pp,
                                         IDirect3DDevice9 **out) {
    if (pp) { /* remember the mode we started in, to recognise a resolution change */
        g_bb_w = pp->BackBufferWidth;
        g_bb_h = pp->BackBufferHeight;
        if (!g_bb_w || !g_bb_h) {
            HWND window = pp->hDeviceWindow ? pp->hDeviceWindow : focus;
            RECT r;
            if (window && GetClientRect(window, &r) && r.right > r.left && r.bottom > r.top) {
                g_bb_w = r.right - r.left;
                g_bb_h = r.bottom - r.top;
            }
        }
    }
    if (make_windowed(pp)) {
        HWND window = pp->hDeviceWindow ? pp->hDeviceWindow : focus;
        cover_monitor(window);
        say("CreateDevice: fullscreen %ux%u made a borderless window", pp->BackBufferWidth,
            pp->BackBufferHeight);
    }
    return g_create_device(d3d, adapter, type, focus, flags, pp, out);
}

/* IDirect3D9::CreateDevice is slot 16; every IDirect3D9 shares the vtable. */
static void hook_create_slot(void **vtable) {
    DWORD old;
    if (vtable[16] == (void *)hook_create_device) return;
    if (!VirtualProtect(&vtable[16], 4, PAGE_READWRITE, &old)) {
        say("could not hook CreateDevice: no borderless window");
        return;
    }
    g_create_device = (CreateDeviceFn)vtable[16];
    g_create_slot = &vtable[16];
    InterlockedExchangePointer(&vtable[16], (void *)hook_create_device);
    VirtualProtect(&vtable[16], 4, old, &old);
}

/* ---- Hooking Present ----------------------------------------------------- */

typedef HRESULT(WINAPI *PresentFn)(IDirect3DDevice9 *, const RECT *, const RECT *, HWND,
                                   const RGNDATA *);
static PresentFn g_present;
static volatile LONG g_inflight, g_unloading;
static int overlay_fault(EXCEPTION_POINTERS *info) {
    say("overlay fault at %p (eip %p), dll base %p",
        info->ExceptionRecord->ExceptionAddress, (void *)(UINT_PTR)info->ContextRecord->Eip,
        (void *)g_module);
    return EXCEPTION_EXECUTE_HANDLER;
}
static BYTE *g_hotpatched;     /* the hooked function, if hot-patched */
static BYTE *g_chained;        /* a jmp another hook put at Present's start, now aimed at ours */
static LONG g_chained_old;     /* its old displacement */
static BYTE g_original[7];     /* the padding and mov edi, edi it replaced */
static void **g_vtable_slot;   /* else the vtable entry */
static void *g_vtable_old;

static HRESULT WINAPI hook_present(IDirect3DDevice9 *d, const RECT *src, const RECT *dst,
                                   HWND window, const RGNDATA *dirty) {
    InterlockedIncrement(&g_inflight);
    { /* One perf sample: this frame's interval, and the overlay draw
         time accumulated since the last Present (this frame's UI-pass
         draw, usually). */
        static LARGE_INTEGER last;
        static int have_last, logged;
        LARGE_INTEGER now;
        QueryPerformanceCounter(&now);
        float frame_ms = have_last ? perf_delta_ms(&last, &now) : 0.0f;
        last = now;
        have_last = 1;
        if (frame_ms > 250.0f) frame_ms = 250.0f;
        g_perf_frame[g_perf_head] = frame_ms;
        g_perf_ovl[g_perf_head] = g_perf_ovl_calls ? g_perf_ovl_sum / g_perf_ovl_calls : 0.0f;
        g_perf_ovl_sum = 0;
        g_perf_ovl_calls = 0;
        g_perf_head = (g_perf_head + 1) % PERF_N;
        if (g_perf_n < PERF_N) g_perf_n++;
        if (g_debug && ++logged >= 600) {
            float avg_f, avg_o, max_f;
            logged = 0;
            perf_avgs(&avg_f, &avg_o, &max_f);
            say("perf: frame %.2f ms avg (max %.1f, %.0f fps), overlay draw %.3f ms (%.1f%%)",
                avg_f, max_f, avg_f > 0 ? 1000.0f / avg_f : 0.0f, avg_o,
                avg_f > 0 ? avg_o / avg_f * 100.0f : 0.0f);
        }
    }
    if (g_release_rt) release_map_rt();
    if (g_release_all && g_texture) {
        IDirect3DTexture9_Release(g_texture);
        g_texture = NULL;
    }
    if (!g_unloading && !g_failed && !g_release_rt) {
        __try {
            overlay(d);
        } __except (overlay_fault(GetExceptionInformation())) {
            g_failed = 1;
            say("overlay raised 0x%08lx; drawing stopped", GetExceptionCode());
        }
    }
    HRESULT result = g_present(d, src, dst, window, dirty);
    InterlockedDecrement(&g_inflight);
    return result;
}

typedef HRESULT(WINAPI *ResetFn)(IDirect3DDevice9 *, D3DPRESENT_PARAMETERS *);
static ResetFn g_reset;
static void **g_reset_slot;
static HRESULT WINAPI hook_reset(IDirect3DDevice9 *d, D3DPRESENT_PARAMETERS *pp) {
    __try {
        release_map_rt(); /* a default-pool resource left alive makes Reset fail */
        UINT w = pp ? pp->BackBufferWidth : 0, h = pp ? pp->BackBufferHeight : 0;
        int resized = g_bb_w && (w != g_bb_w || h != g_bb_h);
        if (resized) {
            /* Everything we cached belongs to the old device state. */
            say("Reset: %ux%u -> %ux%u (resolution change)", g_bb_w, g_bb_h, w, h);
            g_frame_surf = NULL;
            g_movie_obj = 0;
            g_movie_pass = 0;
            g_movie_size_ok = 0;
        }
        if (make_windowed(pp)) {
            /* Fullscreen is never wanted: a real mode switch would also
               disturb the other displays. With the window already covering
               the monitor, the new backbuffer is simply presented into it. */
            D3DDEVICE_CREATION_PARAMETERS created;
            HWND window = pp->hDeviceWindow;
            if (!window && SUCCEEDED(IDirect3DDevice9_GetCreationParameters(d, &created)))
                window = created.hFocusWindow;
            cover_monitor(window);
            say("Reset: fullscreen %ux%u kept a borderless window", pp->BackBufferWidth,
                pp->BackBufferHeight);
        }
        HRESULT hr = g_reset(d, pp);
        if (FAILED(hr)) {
            say("Reset %ux%u failed: 0x%08lx", w, h, (unsigned long)hr);
        } else if (pp && pp->BackBufferWidth && pp->BackBufferHeight) {
            g_bb_w = pp->BackBufferWidth;
            g_bb_h = pp->BackBufferHeight;
        }
        return hr;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        say("Reset hook raised 0x%08lx", GetExceptionCode());
        return D3DERR_DEVICELOST;
    }
}

static void hook_reset_slot(void **vtable) {
    DWORD old;
    if (vtable[16] == (void *)hook_reset) return;
    if (g_reset_slot && VirtualProtect(g_reset_slot, 4, PAGE_READWRITE, &old)) {
        InterlockedExchangePointer(g_reset_slot, (void *)g_reset);
        VirtualProtect(g_reset_slot, 4, old, &old);
        g_reset_slot = NULL;
    }
    if (!VirtualProtect(&vtable[16], 4, PAGE_READWRITE, &old)) {
        say("could not hook Reset: the map is drawn without its fade");
        g_release_rt = 1;
        return;
    }
    g_reset = (ResetFn)vtable[16];
    g_reset_slot = &vtable[16];
    InterlockedExchangePointer(&vtable[16], (void *)hook_reset);
    VirtualProtect(&vtable[16], 4, old, &old);
}

static int hook(void **vtable) {
    BYTE *f = (BYTE *)vtable[17];
    DWORD old;
    int padded = 1;
    for (int i = 1; i <= 5; i++) padded &= f[-i] == 0x90 || f[-i] == 0xCC;
    /* Older copies of this DLL left their jmp in the padding; it is unused. */
    if (f[-5] == 0xE9) padded = 1;
    if (f[0] == 0x8B && f[1] == 0xFF && padded &&
        VirtualProtect(f - 5, 7, PAGE_EXECUTE_READWRITE, &old)) {
        /* Hot-patch: jmp hook in the padding, then a short jmp back onto it. */
        g_present = (PresentFn)(f + 2);
        memcpy(g_original, f - 5, 7);
        if (g_original[0] == 0xE9) memset(g_original, 0xCC, 5);
        f[-5] = 0xE9;
        *(LONG *)(f - 4) = (LONG)((BYTE *)hook_present - f);
        *(volatile WORD *)f = 0xF9EB;
        VirtualProtect(f - 5, 7, old, &old);
        FlushInstructionCache(GetCurrentProcess(), f - 5, 7);
        g_hotpatched = f;
        say("hot-patched Present at %p", f);
        return 1;
    }
    if (f[0] == 0xE9 && VirtualProtect(f, 5, PAGE_EXECUTE_READWRITE, &old)) {
        /* Another hook (an overlay) jumps away from Present's start: aim its
           jmp at ours and call on into its target, so both keep working. */
        g_chained_old = *(LONG *)(f + 1);
        g_present = (PresentFn)(f + 5 + g_chained_old);
        InterlockedExchange((volatile LONG *)(f + 1), (LONG)((BYTE *)hook_present - (f + 5)));
        VirtualProtect(f, 5, old, &old);
        FlushInstructionCache(GetCurrentProcess(), f, 5);
        g_chained = f;
        say("Present at %p already jumps to %p (another hook): chained in front of it", f, (void *)g_present);
        return 1;
    }
    say("Present at %p starts %02x %02x %02x: patching the vtable instead", f, f[0], f[1], f[2]);
    if (!VirtualProtect(&vtable[17], 4, PAGE_READWRITE, &old)) return 0;
    g_present = (PresentFn)f;
    g_vtable_old = f;
    g_vtable_slot = &vtable[17];
    InterlockedExchangePointer(&vtable[17], (void *)hook_present);
    VirtualProtect(&vtable[17], 4, old, &old);
    return 1;
}

/* ---- Drawing before the game UI --------------------------------------------
   The game's 2D UI - the HUD movie with its letterbox bars, the pause menu and
   the frontend menus - is drawn at the end of the frame by one renderer: every
   such draw call is made from these two call sites in the executable (measured,
   stable across runs; the 3D world and the post-processing chain have their
   own). The whole finished frame, scene and UI alike, lives in a full-size
   render target that is then copied to the backbuffer, and the UI draws
   straight into it. Drawing the overlay into that same target at the first
   full-size UI draw of the frame therefore puts it under all of the UI: menus
   and bars simply cover it - no fade, no clip, no timing. A frame that never
   reaches that pass draws at Present instead. */
#define UI_DRAW_INDEXED 0x1367DBu /* IDirect3DDevice9::DrawIndexedPrimitive */
#define UI_DRAW_UP      0x13601Bu /* IDirect3DDevice9::DrawPrimitiveUP */
#define FRAME_STRETCH   0x10E496u /* the StretchRect that copies the frame to the backbuffer */

static DWORD g_exe_base, g_exe_end;
static int g_ui_hook;                 /* the draw hooks are in place */
static void *g_cur_tex[16];           /* textures bound, per stage */

static void ui_install(IDirect3DDevice9 *d);

/* A draw call made by the game's UI renderer? */
static int is_ui_draw(void *caller) {
    DWORD off = (DWORD)(UINT_PTR)caller - g_exe_base;
    return off == UI_DRAW_INDEXED || off == UI_DRAW_UP;
}

/* Is the current target the very surface the game copies onto the backbuffer?
   Exact, so no other full-size target (an enlarged movie, a post-process
   buffer) can be mistaken for the frame. */
static int frame_target(IDirect3DDevice9 *d) {
    IDirect3DSurface9 *rt = NULL;
    int same = 0;
    if (SUCCEEDED(IDirect3DDevice9_GetRenderTarget(d, 0, &rt))) {
        same = g_frame_surf && (void *)rt == g_frame_surf;
        IDirect3DSurface9_Release(rt);
    }
    return same;
}

/* Is the current target the size of the screen (the backbuffer, or the frame's
   own full-size target that is copied onto it)? */
static int screen_size_target(IDirect3DDevice9 *d) {
    IDirect3DSurface9 *rt = NULL, *bb = NULL;
    int same = 0;
    if (SUCCEEDED(IDirect3DDevice9_GetRenderTarget(d, 0, &rt)) &&
        SUCCEEDED(IDirect3DDevice9_GetBackBuffer(d, 0, 0, D3DBACKBUFFER_TYPE_MONO, &bb))) {
        D3DSURFACE_DESC a = {0}, b = {0};
        IDirect3DSurface9_GetDesc(rt, &a);
        IDirect3DSurface9_GetDesc(bb, &b);
        same = a.Width == b.Width && a.Height == b.Height;
    }
    if (rt) IDirect3DSurface9_Release(rt);
    if (bb) IDirect3DSurface9_Release(bb);
    return same;
}

typedef HRESULT(WINAPI *SetTexFn)(IDirect3DDevice9 *, DWORD, IDirect3DBaseTexture9 *);
static SetTexFn g_set_tex;
typedef HRESULT(WINAPI *StretchFn)(IDirect3DDevice9 *, IDirect3DSurface9 *, const RECT *, IDirect3DSurface9 *, const RECT *, D3DTEXTUREFILTERTYPE);
static StretchFn g_stretch;
typedef HRESULT(WINAPI *DrawFn)(IDirect3DDevice9 *, D3DPRIMITIVETYPE, UINT, UINT);
typedef HRESULT(WINAPI *DrawIdxFn)(IDirect3DDevice9 *, D3DPRIMITIVETYPE, INT, UINT, UINT, UINT, UINT);
typedef HRESULT(WINAPI *DrawUPFn)(IDirect3DDevice9 *, D3DPRIMITIVETYPE, UINT, const void *, UINT);
typedef HRESULT(WINAPI *DrawIdxUPFn)(IDirect3DDevice9 *, D3DPRIMITIVETYPE, UINT, UINT, UINT, const void *,
                                     D3DFORMAT, const void *, UINT);
static DrawFn g_draw_p;
static DrawIdxFn g_draw_idx;
static DrawUPFn g_draw_up;
static DrawIdxUPFn g_draw_idx_up;
typedef HRESULT(WINAPI *CreateTexFn)(IDirect3DDevice9 *, UINT, UINT, UINT, DWORD, D3DFORMAT, D3DPOOL,
                                     IDirect3DTexture9 **, HANDLE *);
static CreateTexFn g_create_tex;
static void **g_slots[7];
static void *g_slots_old[7];
static int g_slots_n;

static void ui_patch(void **vtable, int slot, void *fn) {
    DWORD old;
    if (g_slots_n >= 7 || !VirtualProtect(&vtable[slot], 4, PAGE_READWRITE, &old)) return;
    g_slots_old[g_slots_n] = vtable[slot];
    g_slots[g_slots_n++] = &vtable[slot];
    InterlockedExchangePointer(&vtable[slot], fn);
    VirtualProtect(&vtable[slot], 4, old, &old);
}

static void ui_uninstall(void) {
    DWORD old;
    for (int i = g_slots_n - 1; i >= 0; i--) {
        if (g_slots[i] && VirtualProtect(g_slots[i], 4, PAGE_READWRITE, &old)) {
            InterlockedExchangePointer(g_slots[i], g_slots_old[i]);
            VirtualProtect(g_slots[i], 4, old, &old);
        }
    }
    g_slots_n = 0;
    g_ui_hook = 0;
}

static void before_draw_inner(IDirect3DDevice9 *d, void *caller) {
    /* Is the game drawing its own car-side HUD this frame? Its movie is the
       signal for when ours should be on screen: it stops being drawn in
       every cinematic and comes back when the race does. */
    if (!g_self_draw && g_movie_tex) {
        for (int st = 0; st < 16; st++)
            if ((IDirect3DTexture9 *)g_cur_tex[st] == g_movie_tex) {
                g_game_hud_frame = g_frames;
                break;
            }
    }
    if (!g_ui_hook || g_self_draw || !g_visible) return;
    if (!is_ui_draw(caller)) return;
    if (g_hud_drawn) return;
    /* The frame's surface is known from the game's own copy of it to the
       backbuffer; before that (the first frames of a race) fall back to the
       size test. */
    if (g_frame_surf ? !frame_target(d) : !screen_size_target(d)) return;
    if (InterlockedCompareExchange(&g_hud_drawn, 1, 0) != 0) return;
    draw_overlay(d, 0); /* inside the game's scene, into its own target */
}

/* A fault in here runs inside the game's own rendering, where an exception
   would take the game down with it: stop drawing inside the frame instead. */
static void before_draw(IDirect3DDevice9 *d, void *caller) {
    __try {
        before_draw_inner(d, caller);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        g_ui_hook = 0;
        say("HUD hook raised 0x%08lx; drawing at Present only", GetExceptionCode());
    }
}

/* The in-race HUD movie (position, lap, the power meter beside the car) is
   rendered into a 512x288 texture and then stretched over the screen, so all
   of its text is blocky. Give that one texture the size of the screen, and
   patch the movie renderer's own copy of its size (the object holds it at
   +0x64/+0x68, and CreateTexture receives &object[0x60] as ppTexture), so the
   viewport and projection it sets follow and the movie renders at full
   resolution. */
/* The in-race HUD movie is authored at 1280x720 (as every UI movie in the
   ark is) but the game renders it into a 512x288 target and stretches that,
   so its text is rasterised at 0.4x. Render it at its native size instead:
   the movie view scales with the target, so the glyphs rasterise 2.5x bigger
   and the composition is unchanged. The pass block ("HUD_pass") carries the
   same size at +0x4C/+0x50 next to its texture descriptor at +0x64. */
/* The movie's target follows the display: at the screen's height, 16:9, never
   below the movie's native 1280x720 and never above 2560x1440. */
static UINT g_movie_want_w, g_movie_want_h;

static void movie_patch_size(void) {
    if (!g_movie_obj) return;
    DWORD want[2] = {g_movie_want_w, g_movie_want_h};
    if (g_movie_pass) { /* forget a pass block that is no longer ours */
        DWORD owner = 0;
        if (!peek(g_movie_pass + 0x64, &owner, 4) || owner != g_movie_obj) g_movie_pass = 0;
    }
    __try {
        g_memcpy((void *)(UINT_PTR)(g_movie_obj + 0x64), want, sizeof want);
        if (g_movie_pass) g_memcpy((void *)(UINT_PTR)(g_movie_pass + 0x4c), want, sizeof want);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return;
    }
    if (g_movie_pass) return;
    /* The pass block is usually within a couple of MB of the descriptor, but
       that heap arena is not one contiguous run: walk the committed regions
       instead of stepping off the first unreadable page. */
    MEMORY_BASIC_INFORMATION mbi;
    DWORD lo = g_movie_obj > 0x400000u ? g_movie_obj - 0x400000u : 0x10000u;
    DWORD hi = g_movie_obj + 0x400000u;
    for (DWORD at = lo; at < hi;) {
        if (!VirtualQuery((void *)(UINT_PTR)at, &mbi, sizeof mbi)) break;
        DWORD base = (DWORD)(UINT_PTR)mbi.BaseAddress, end = base + (DWORD)mbi.RegionSize;
        if (end <= at) break;
        if (mbi.State == MEM_COMMIT && !(mbi.Protect & PAGE_GUARD) &&
            (mbi.Protect & 0xFF) != PAGE_NOACCESS) {
            DWORD to = end < hi ? end : hi;
            DWORD found = 0, fw = 0, fh = 0;
            DWORD buf[4096];
            DWORD start = (at + 3) & ~3u;
            for (DWORD pos = start; !found && pos + 4 <= to;) {
                DWORD chunk = to - pos < sizeof buf ? to - pos : (DWORD)sizeof buf;
                SIZE_T got = read_mem(pos, buf, chunk);
                size_t cnt = got / 4;
                for (size_t k = 0; k < cnt; k++) {
                    DWORD p = pos + (DWORD)(4 * k);
                    if (p + 4 > to || buf[k] != g_movie_obj) continue;
                    DWORD w = 0, h = 0;
                    if (p < 0x18 || !peek(p - 0x18, &w, 4) || !peek(p - 0x14, &h, 4)) continue;
                    if ((w == 512 && h == 288) || (w == g_movie_want_w && h == g_movie_want_h)) {
                        found = p - 0x64;
                        fw = w;
                        fh = h;
                        break;
                    }
                }
                DWORD step = chunk & ~3u;
                if (!step) break;
                pos += step;
            }
            if (found) {
                g_movie_pass = found;
                say("HUD pass at %p: %lux%lu -> %lux%lu", (void *)(UINT_PTR)g_movie_pass,
                    (unsigned long)fw, (unsigned long)fh, (unsigned long)g_movie_want_w,
                    (unsigned long)g_movie_want_h);
                __try {
                    g_memcpy((void *)(UINT_PTR)(g_movie_pass + 0x4c), want, sizeof want);
                } __except (EXCEPTION_EXECUTE_HANDLER) { }
                return;
            }
        }
        at = end;
    }
}

static HRESULT WINAPI hook_create_texture(IDirect3DDevice9 *d, UINT width, UINT height, UINT levels,
                                          DWORD usage, D3DFORMAT format, D3DPOOL pool,
                                          IDirect3DTexture9 **out, HANDLE *shared) {
    if (!g_self_draw && (usage & D3DUSAGE_RENDERTARGET) && width == 512 && height == 288) {
        g_movie_want_w = 1280; /* the movie's native size: 1x */
        g_movie_want_h = 720;
        HRESULT r = g_create_tex(d, g_movie_want_w, g_movie_want_h, levels, usage, format, pool, out,
                                 shared);
        if (FAILED(r)) { /* keep the movie working at whatever size succeeds */
            g_movie_want_w = width;
            g_movie_want_h = height;
            r = g_create_tex(d, width, height, levels, usage, format, pool, out, shared);
        }
        if (SUCCEEDED(r) && out) {
            g_movie_tex = *out;
            g_movie_obj = (DWORD)(UINT_PTR)out - 0x60;
            g_movie_pass = 0;
            g_movie_size_ok = 1;
            say("HUD movie %ux%u -> %lux%lu, object %p", width, height,
                (unsigned long)g_movie_want_w, (unsigned long)g_movie_want_h, (void *)out);
            movie_patch_size();
        }
        return r;
    }
    return g_create_tex(d, width, height, levels, usage, format, pool, out, shared);
}

static HRESULT WINAPI hook_stretch(IDirect3DDevice9 *d, IDirect3DSurface9 *src, const RECT *sr,
                                   IDirect3DSurface9 *dst, const RECT *dr, D3DTEXTUREFILTERTYPE filter) {
    HRESULT r = g_stretch(d, src, sr, dst, dr, filter);
    DWORD off = (DWORD)(UINT_PTR)_ReturnAddress() - g_exe_base;
    if (src && off == FRAME_STRETCH && g_frame_surf != (void *)src) {
        D3DSURFACE_DESC sd = {0};
        IDirect3DSurface9_GetDesc(src, &sd);
        g_frame_surf = (void *)src;
        say("frame target: surface %p %ux%u", (void *)src, sd.Width, sd.Height);
    }
    return r;
}

static HRESULT WINAPI hook_set_texture(IDirect3DDevice9 *d, DWORD stage, IDirect3DBaseTexture9 *t) {
    if (stage < 16 && !g_self_draw) g_cur_tex[stage] = t;
    return g_set_tex(d, stage, t);
}


static HRESULT WINAPI hook_draw_prim(IDirect3DDevice9 *d, D3DPRIMITIVETYPE type, UINT start, UINT count) {
    InterlockedIncrement(&g_inflight);
    before_draw(d, _ReturnAddress());
    HRESULT r = g_draw_p(d, type, start, count);
    InterlockedDecrement(&g_inflight);
    return r;
}
static HRESULT WINAPI hook_draw_indexed(IDirect3DDevice9 *d, D3DPRIMITIVETYPE type, INT base,
                                        UINT min_index, UINT vertices, UINT start, UINT count) {
    InterlockedIncrement(&g_inflight);
    before_draw(d, _ReturnAddress());
    HRESULT r = g_draw_idx(d, type, base, min_index, vertices, start, count);
    InterlockedDecrement(&g_inflight);
    return r;
}
static HRESULT WINAPI hook_draw_up(IDirect3DDevice9 *d, D3DPRIMITIVETYPE type, UINT count,
                                   const void *vertices, UINT stride) {
    InterlockedIncrement(&g_inflight);
    before_draw(d, _ReturnAddress());
    HRESULT r = g_draw_up(d, type, count, vertices, stride);
    InterlockedDecrement(&g_inflight);
    return r;
}
static HRESULT WINAPI hook_draw_idx_up(IDirect3DDevice9 *d, D3DPRIMITIVETYPE type, UINT min_index,
                                       UINT vertices, UINT count, const void *indices, D3DFORMAT format,
                                       const void *stream, UINT stride) {
    InterlockedIncrement(&g_inflight);
    before_draw(d, _ReturnAddress());
    HRESULT r = g_draw_idx_up(d, type, min_index, vertices, count, indices, format, stream, stride);
    InterlockedDecrement(&g_inflight);
    return r;
}

static void ui_install(IDirect3DDevice9 *d) {
    if (g_ui_hook) return;
    if (!g_bb_w) { /* injected into a running session: learn the current mode */
        IDirect3DSurface9 *bb = NULL;
        if (SUCCEEDED(IDirect3DDevice9_GetBackBuffer(d, 0, 0, D3DBACKBUFFER_TYPE_MONO, &bb))) {
            D3DSURFACE_DESC bd = {0};
            IDirect3DSurface9_GetDesc(bb, &bd);
            IDirect3DSurface9_Release(bb);
            g_bb_w = bd.Width;
            g_bb_h = bd.Height;
        }
    }
    {   /* the game executable's range, to recognise its call sites */
        BYTE *b = (BYTE *)GetModuleHandleA(NULL);
        g_exe_base = (DWORD)(UINT_PTR)b;
        DWORD nt = b ? *(DWORD *)(b + 0x3C) : 0;
        DWORD size = nt ? *(DWORD *)(b + nt + 0x18 + 56) : 0;
        g_exe_end = g_exe_base + (size ? size : 0x2000000);
        say("game exe %p..%p, UI callers %p %p", (void *)(UINT_PTR)g_exe_base,
            (void *)(UINT_PTR)g_exe_end, (void *)(UINT_PTR)(g_exe_base + UI_DRAW_INDEXED),
            (void *)(UINT_PTR)(g_exe_base + UI_DRAW_UP));
    }
    void **vt = *(void ***)d;
    /* IDirect3DDevice9 vtable: 65 SetTexture, 81 DrawPrimitive,
       82 DrawIndexedPrimitive, 83 DrawPrimitiveUP, 84 DrawIndexedPrimitiveUP. */
    g_create_tex = (CreateTexFn)vt[23];
    g_set_tex = (SetTexFn)vt[65];
    ui_patch(vt, 23, (void *)hook_create_texture);
    g_draw_p = (DrawFn)vt[81];
    g_draw_idx = (DrawIdxFn)vt[82];
    g_draw_up = (DrawUPFn)vt[83];
    g_draw_idx_up = (DrawIdxUPFn)vt[84];
    ui_patch(vt, 65, (void *)hook_set_texture);
    ui_patch(vt, 81, (void *)hook_draw_prim);
    ui_patch(vt, 82, (void *)hook_draw_indexed);
    ui_patch(vt, 83, (void *)hook_draw_up);
    ui_patch(vt, 84, (void *)hook_draw_idx_up);
    g_stretch = (StretchFn)vt[34];
    ui_patch(vt, 34, (void *)hook_stretch);
    g_ui_hook = g_slots_n == 7;
    say("drawing the HUD under the game's UI: %s", g_ui_hook ? "on" : "hooks failed");
}

static void unhook(void) {
    DWORD old;
    int ci;
    for (ci = 0; ci < 4; ci++) {
        if (!g_cursor_slots[ci]) continue;
        if (VirtualProtect(g_cursor_slots[ci], 4, PAGE_READWRITE, &old)) {
            memcpy(g_cursor_slots[ci], &g_cursor_saved[ci], 4);
            VirtualProtect(g_cursor_slots[ci], 4, old, &old);
        }
        g_cursor_slots[ci] = NULL;
    }
#ifdef OVERLAY_DEV
    sight_forget();
#endif
    boot_unhook_xinput();
    bind_unhook();
    resolve_unhook();
    mapfeed_unhook();
    gamelog_unhook();
    thread_unhook();
    ui_uninstall();
    if (g_ad_state == 1) {
        BYTE *fn = (BYTE *)(UINT_PTR)AD_SELECTOR;
        if (VirtualProtect(fn, 6, PAGE_EXECUTE_READWRITE, &old)) {
            memcpy(fn, g_ad_saved, 6);
            VirtualProtect(fn, 6, old, &old);
            FlushInstructionCache(GetCurrentProcess(), fn, 6);
        }
        g_ad_state = 0;
    }
    if (g_chained && VirtualProtect(g_chained, 5, PAGE_EXECUTE_READWRITE, &old)) {
        InterlockedExchange((volatile LONG *)(g_chained + 1), g_chained_old);
        VirtualProtect(g_chained, 5, old, &old);
        FlushInstructionCache(GetCurrentProcess(), g_chained, 5);
        g_chained = NULL;
    }
    if (g_reset_slot && VirtualProtect(g_reset_slot, 4, PAGE_READWRITE, &old)) {
        InterlockedExchangePointer(g_reset_slot, (void *)g_reset);
        VirtualProtect(g_reset_slot, 4, old, &old);
        g_reset_slot = NULL;
    }
    if (g_create_slot && VirtualProtect(g_create_slot, 4, PAGE_READWRITE, &old)) {
        InterlockedExchangePointer(g_create_slot, (void *)g_create_device);
        VirtualProtect(g_create_slot, 4, old, &old);
        g_create_slot = NULL;
    }
    if (g_hotpatched && VirtualProtect(g_hotpatched - 5, 7, PAGE_EXECUTE_READWRITE, &old)) {
        *(volatile WORD *)g_hotpatched = 0xFF8B; /* mov edi, edi, first */
        memcpy(g_hotpatched - 5, g_original, 5);
        VirtualProtect(g_hotpatched - 5, 7, old, &old);
        FlushInstructionCache(GetCurrentProcess(), g_hotpatched - 5, 7);
        g_hotpatched = NULL;
    }
    if (g_vtable_slot && VirtualProtect(g_vtable_slot, 4, PAGE_READWRITE, &old)) {
        InterlockedExchangePointer(g_vtable_slot, g_vtable_old);
        VirtualProtect(g_vtable_slot, 4, old, &old);
        g_vtable_slot = NULL;
    }
}

/* A throwaway device gives the address of Present; the game's device shares it. */
static DWORD WINAPI install(LPVOID unused) {
    (void)unused;
    /* CreateDevice first: the game must not create its device before the
       hook is in. The font and track can wait. */
    IDirect3D9 *early = Direct3DCreate9(D3D_SDK_VERSION);
    if (early) {
        hook_create_slot(*(void ***)early);
        IDirect3D9_Release(early);
    }
    load_font();
    want_game_font();
    load_track();
    maybe_hook_threads(); /* dev: log who creates threads (thread-count creep) */
    maybe_hook_crash_dump(); /* dev: minidump on an unhandled exception */
    HWND window = CreateWindowExA(0, "STATIC", "overlay", WS_OVERLAPPEDWINDOW, 0, 0, 64, 64, NULL,
                                  NULL, NULL, NULL);
    IDirect3D9 *d3d = Direct3DCreate9(D3D_SDK_VERSION);
    IDirect3DDevice9 *device = NULL;
    if (d3d && window) {
        D3DPRESENT_PARAMETERS pp;
        memset(&pp, 0, sizeof pp);
        pp.Windowed = TRUE;
        pp.SwapEffect = D3DSWAPEFFECT_DISCARD;
        pp.BackBufferFormat = D3DFMT_UNKNOWN;
        pp.BackBufferWidth = pp.BackBufferHeight = 64;
        pp.hDeviceWindow = window;
        static const D3DDEVTYPE types[] = {D3DDEVTYPE_HAL, D3DDEVTYPE_NULLREF};
        for (int i = 0; i < 2 && !device; i++) {
            HRESULT hr = IDirect3D9_CreateDevice(d3d, D3DADAPTER_DEFAULT, types[i], window,
                                                 D3DCREATE_SOFTWARE_VERTEXPROCESSING, &pp, &device);
            if (FAILED(hr)) {
                say("CreateDevice(type %d) failed: 0x%08lx", (int)types[i], hr);
                device = NULL;
            }
        }
    }
    if (device) {
        if (!hook(*(void ***)device)) say("could not hook Present");
        else hook_reset_slot(*(void ***)device);
        IDirect3DDevice9_Release(device);
    }
    if (d3d) IDirect3D9_Release(d3d);
    if (window) DestroyWindow(window);
    return 0;
}

/* ---- One overlay per process ---------------------------------------------

   Release builds keep the original rule: one named mutex, and a second copy
   (dinput8.dll plus an .asi loader, say) only forwards and never draws.

   Development builds (OVERLAY_DEV, the injected overlay.dll) use a named
   semaphore as the active-instance token.  A new injection signals the
   running copy's stop event; that copy unloads itself and releases the
   semaphore, and the new one takes over.  An installed release copy still
   prevents a dev injection from running. */

static HANDLE g_instance_mutex; /* release build */
#ifdef OVERLAY_DEV
static HANDLE g_dev_sem;
static HANDLE g_dev_stop;
static int g_dev_owned;
static int g_dev_active;
#endif

static void overlay_dir(HINSTANCE instance) {
    g_module = instance;
    DisableThreadLibraryCalls(instance);
    GetModuleFileNameA(instance, g_dir, MAX_PATH);
    char *slash = strrchr(g_dir, '\\');
    if (slash) *slash = 0;
}

static void overlay_start(void) {
    char path[MAX_PATH];
    snprintf(path, sizeof path, "%s\\overlay.log", g_dir);
    g_log = fopen(path, "a");
    say("loaded into pid %lu", GetCurrentProcessId());
    /* At load, not at the first frame: the game caches its XInputGetState
       pointer during its own start-up, and a hook installed afterwards
       never sees a call. Everything here only reads memory, patches the
       IAT and starts threads that peek and Sleep. */
    if (hook_mask() & HOOK_BOOT) {
        maybe_boot_start();
        maybe_hook_xinput();
    }
    HANDLE thread = CreateThread(NULL, 0, install, NULL, 0, NULL);
    if (thread) CloseHandle(thread);
}

static void overlay_cleanup(void) {
    /* FreeLibrary (eject.exe): restore Present and let calls in flight leave. */
    boot_quiesce(); /* no boot thread may still run this code after unload */
    g_release_rt = 1; /* the next frame releases the map's render target */
    g_release_all = 1; /* and the font's texture */
    for (int i = 0; i < 100 && (g_map_rt || g_texture); i++) Sleep(10);
    if (g_map_rt) say("map render target not released (no frame drawn): a Reset will fail");
    g_unloading = 1;
    ui_hooks_uninstall();
    unhook();
    for (int i = 0; i < 400 && (g_inflight || g_ad_inflight || g_cursor_inflight); i++) Sleep(5);
    Sleep(50);
    /* the heap memory, which the game's process keeps otherwise */
    for (int i = 0; i < L_COUNT; i++) {
        free(g_layers[i].v);
        g_layers[i].v = NULL;
        g_layers[i].n = g_layers[i].cap = 0;
    }
    if (g_game_atlas.alpha) free(g_game_atlas.alpha);
    g_game_atlas.alpha = NULL;
    say("unloaded (%ld frames drawn)", g_frames);
    if (g_log) fclose(g_log);
    g_log = NULL;
}

#ifdef OVERLAY_DEV
static void dev_name(char *buf, size_t size, const char *kind) {
    snprintf(buf, size, "Local\\splitsecpclive-overlay-%s-%lu", kind, GetCurrentProcessId());
}

static DWORD WINAPI dev_stop_thread(LPVOID unused) {
    (void)unused;
    char name[80];
    dev_name(name, sizeof name, "stop");
    HANDLE event = OpenEventA(SYNCHRONIZE, FALSE, name);
    if (!event) return 0;
    WaitForSingleObject(event, INFINITE);
    CloseHandle(event);
    g_unloading = 1;
    FreeLibraryAndExitThread(g_module, 0);
}

static DWORD WINAPI dev_takeover(LPVOID unused) {
    (void)unused;
    char name[80];
    dev_name(name, sizeof name, "stop");
    HANDLE event = OpenEventA(EVENT_MODIFY_STATE, FALSE, name);
    if (!event) {
        say("dev: the running copy has no stop event; not replacing it");
        if (g_dev_sem) CloseHandle(g_dev_sem);
        g_dev_sem = NULL;
        FreeLibraryAndExitThread(g_module, 0);
    }
    SetEvent(event);
    CloseHandle(event);
    DWORD wait = WaitForSingleObject(g_dev_sem, 15000);
    if (wait != WAIT_OBJECT_0 && wait != WAIT_ABANDONED) {
        say("dev: the running copy did not release the overlay (wait %lu)", (unsigned long)wait);
        if (g_dev_sem) CloseHandle(g_dev_sem);
        g_dev_sem = NULL;
        FreeLibraryAndExitThread(g_module, 0);
    }
    g_dev_owned = 1;
    g_dev_active = 1;
    g_dev_stop = CreateEventA(NULL, FALSE, FALSE, name);
    if (g_dev_stop) {
        HANDLE thread = CreateThread(NULL, 0, dev_stop_thread, NULL, 0, NULL);
        if (thread) CloseHandle(thread);
    }
    overlay_start();
    say("dev: replaced the injected overlay");
    return 0;
}
#endif

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID reserved) {
    if (reason == DLL_PROCESS_ATTACH) {
#ifdef OVERLAY_DEV
        char name[80];
        overlay_dir(instance);
        /* An installed release copy must not be displaced by an injection. */
        dev_name(name, sizeof name, "release");
        HANDLE release = OpenMutexA(SYNCHRONIZE, FALSE, name);
        if (!release) {
            snprintf(name, sizeof name, "Local\\splitsecpclive-overlay-%lu", GetCurrentProcessId());
            release = OpenMutexA(SYNCHRONIZE, FALSE, name); /* build before this one */
        }
        if (release) {
            CloseHandle(release);
            return TRUE;
        }
        dev_name(name, sizeof name, "dev");
        g_dev_sem = CreateSemaphoreA(NULL, 1, 1, name);
        if (!g_dev_sem) return TRUE;
        if (WaitForSingleObject(g_dev_sem, 0) == WAIT_OBJECT_0) {
            g_dev_owned = 1;
            g_dev_active = 1;
            dev_name(name, sizeof name, "stop");
            g_dev_stop = CreateEventA(NULL, FALSE, FALSE, name);
            if (g_dev_stop) {
                HANDLE thread = CreateThread(NULL, 0, dev_stop_thread, NULL, 0, NULL);
                if (thread) CloseHandle(thread);
            }
            overlay_start();
        } else {
            /* Another dev copy owns the semaphore: replace it. */
            HANDLE thread = CreateThread(NULL, 0, dev_takeover, NULL, 0, NULL);
            if (thread) CloseHandle(thread);
            else {
                CloseHandle(g_dev_sem);
                g_dev_sem = NULL;
            }
        }
#else
        char name[80];
        overlay_dir(instance);
        snprintf(name, sizeof name, "Local\\splitsecpclive-overlay-release-%lu", GetCurrentProcessId());
        g_instance_mutex = CreateMutexA(NULL, FALSE, name);
        if (!g_instance_mutex || GetLastError() == ERROR_ALREADY_EXISTS) {
            if (g_instance_mutex) CloseHandle(g_instance_mutex);
            g_instance_mutex = NULL;
            return TRUE; /* another copy draws the overlay */
        }
        overlay_start();
#endif
    } else if (reason == DLL_PROCESS_DETACH && reserved == NULL) {
#ifdef OVERLAY_DEV
        if (g_dev_active) {
            overlay_cleanup();
            g_dev_active = 0;
        }
        if (g_dev_stop) CloseHandle(g_dev_stop);
        g_dev_stop = NULL;
        if (g_dev_sem) {
            if (g_dev_owned) ReleaseSemaphore(g_dev_sem, 1, NULL);
            CloseHandle(g_dev_sem);
            g_dev_sem = NULL;
            g_dev_owned = 0;
        }
#else
        if (g_instance_mutex) {
            overlay_cleanup();
            CloseHandle(g_instance_mutex);
            g_instance_mutex = NULL;
        }
#endif
    }
    return TRUE;
}

/* The dinput8 proxy section lives in proxy.c (kept separate: it only needs the
   helpers in overlay_internal.h). */
