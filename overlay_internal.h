/* Parts of the overlay split out of overlay.c into their own files
   (paste.c, bindhook.c, boot.c, proxy.c): what they share with the rest
   lives here, defined in overlay.c. */
#ifndef OVERLAY_INTERNAL_H
#define OVERLAY_INTERNAL_H

#ifndef CINTERFACE
#define CINTERFACE
#endif
#ifndef COBJMACROS
#define COBJMACROS
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <windows.h>
#include <d3d9.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Game addresses (docs/game-internals.md). */
#define RUN_STATE 0x00D66B14u
#define RUN_STATE_VTABLE 0x00BA36A4u
#define HANDLING_TABLE 0x00D6A04Cu
#define HANDLING_STRIDE 0xFA8u
#define CAMERA_MANAGER 0x00D67710u
#define CAMERA_VIEW 0x430u

extern char g_dir[MAX_PATH];
void say(const char *fmt, ...);
int peek(DWORD address, void *out, size_t size);
DWORD word(DWORD address);
int game_has_focus(void);

/* paste.c */
int race_active_now(void);
int paste_in_progress(void);
void paste_drive(void);
void paste_clipboard(void);
void paste_text(const char *text);
void keys_drive(void);
void countdown_watch_install(void);
int countdown_focus_take(void);
void countdown_watch_race_start(void);
void ui_hooks_uninstall(void);

/* bindhook.c */
void maybe_hook_bind(void);
void bind_unhook(void);
void maybe_hook_resolve(void);
void resolve_unhook(void);

/* mapfeed.c */
#define MAPFEED_NODES 1024
#define MAPFEED_LINKS 2048
typedef struct {
    int index, flags; /* 1 provisional, 2 edges measured */
    float confidence, origin[3], a[3], b[3];
} ServerNode;
typedef struct {
    unsigned generation, matches;
    int track, n, links;
    ServerNode node[MAPFEED_NODES];
    unsigned short from[MAPFEED_LINKS], to[MAPFEED_LINKS];
} ServerMap;
void maybe_hook_mapfeed(void);
void maybe_hook_gamelog(void);
void gamelog_unhook(void);
void mapfeed_unhook(void);
void mapfeed_reset(void);
void mapfeed_copy(ServerMap *out, unsigned *generation);
/* A car the server drives: where it means it to be, in the map's frame. */
typedef struct {
    unsigned pid;
    int node;
    float pos[3], target[2], yaw, speed;
} ServerCar;
#define MAPFEED_CARS 8
int mapfeed_cars(ServerCar *out); /* 0 once the answers stop */
/* Where the game has the other players' cars, in the map's frame, sent with
   the next requests. */
typedef struct {
    unsigned char slot;
    char name[16];
    float pos[3];
} SeenCar;
void mapfeed_report(const SeenCar *cars, int n);
/* The track links the game has closed, as node pairs, sent now and then. */
#define MAPFEED_CLOSED 320
void mapfeed_closed(const unsigned short (*links)[2], int n);

/* boot.c */
void maybe_boot_start(void);
void maybe_hook_xinput(void);
void boot_unhook_xinput(void);
void boot_quiesce(void);
void maybe_hook_threads(void); /* threadhook.c: dev thread-creation log */
void thread_unhook(void);
void maybe_hook_crash_dump(void); /* threadhook.c: dev minidump on an unhandled exception */
void focus_game_window(const char *why); /* overlay.c; also used by boot.c at the menu */

#endif
