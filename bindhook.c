/* Extracted from overlay.c; see overlay_internal.h for the parts
   shared with the rest of the overlay. */
#define _WINSOCK_DEPRECATED_NO_WARNINGS /* inet_addr */
#include "overlay_internal.h"

/* ---- Optional tunnel-port redirect (two games behind one NAT) ----------
   The game binds UDP 9103 for its tunnel listen socket. Behind a NAT
   that preserves source ports (Hyper-V Default Switch), a second
   guest on the same host cannot also claim 9103: the first guest's
   mapping wins and the second's tunnel replies demux to the wrong
   guest, so its lobby joins time out. With tunnel_port=<n> in
   overlay.ini, binds to 9103 are redirected to <n> (IAT hook on the
   game's ws2_32/wsock32 bind import), which the game then also
   advertises in its station URL. Off by default. */
typedef int (WSAAPI *BindFn)(SOCKET, const struct sockaddr *, int);
static BindFn g_bind_orig;
static UINT_PTR *g_bind_slot; /* the patched IAT slot, for bind_unhook */
static int g_tunnel_port;
static int g_bind_hook_tried;

static int WSAAPI hook_bind(SOCKET s, const struct sockaddr *name, int namelen) {
    if (name && namelen >= (int)sizeof(struct sockaddr_in) && name->sa_family == AF_INET) {
        struct sockaddr_in copy = *(const struct sockaddr_in *)name;
        if (ntohs(copy.sin_port) == 9103) {
            copy.sin_port = htons((u_short)g_tunnel_port);
            return g_bind_orig(s, (const struct sockaddr *)&copy, namelen);
        }
    }
    return g_bind_orig(s, name, namelen);
}

/* Points the first of the exe's IAT slots holding one of `targets` at
   `hook`, leaving the old value in *orig. Returns the slot, or NULL. The
   game may import by ordinal or through a bound IAT with no usable name
   table, so slots are matched by resolved address. */
static UINT_PTR *iat_swap(const UINT_PTR *targets, int ntargets, UINT_PTR hook, UINT_PTR *orig) {
    BYTE *base = (BYTE *)GetModuleHandleA(NULL);
    IMAGE_DOS_HEADER *dos = (IMAGE_DOS_HEADER *)base;
    IMAGE_NT_HEADERS *nt;
    IMAGE_IMPORT_DESCRIPTOR *desc;
    if (!base || dos->e_magic != IMAGE_DOS_SIGNATURE) return NULL;
    nt = (IMAGE_NT_HEADERS *)(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return NULL;
    desc = (IMAGE_IMPORT_DESCRIPTOR *)(base +
        nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT].VirtualAddress);
    for (; desc->Name; desc++) {
        IMAGE_THUNK_DATA *ft;
        if (!desc->FirstThunk) continue;
        ft = (IMAGE_THUNK_DATA *)(base + desc->FirstThunk);
        for (; ft->u1.Function; ft++) {
            UINT_PTR *slot = (UINT_PTR *)&ft->u1.Function;
            DWORD old;
            int i;
            for (i = 0; i < ntargets; i++)
                if (*slot == targets[i] && *slot != hook) break;
            if (i == ntargets) continue;
            if (!VirtualProtect(slot, sizeof *slot, PAGE_READWRITE, &old)) return NULL;
            *orig = *slot; /* before the hook goes in: a call may come at once */
            *slot = hook;
            VirtualProtect(slot, sizeof *slot, old, &old);
            return slot;
        }
    }
    return NULL;
}

static void iat_restore(UINT_PTR **slot, UINT_PTR orig, const char *what) {
    DWORD old;
    if (!*slot || !orig) return;
    if (VirtualProtect(*slot, sizeof(UINT_PTR), PAGE_READWRITE, &old)) {
        **slot = orig;
        VirtualProtect(*slot, sizeof(UINT_PTR), old, &old);
        say("%s: IAT restored", what);
    }
    *slot = NULL;
}

void maybe_hook_bind(void) {
    char path[MAX_PATH];
    HMODULE ws2, wsock;
    UINT_PTR targets[2];
    int ntargets = 0;
    if (g_bind_hook_tried) return;
    snprintf(path, sizeof path, "%s\\overlay.ini", g_dir);
    g_tunnel_port = GetPrivateProfileIntA("overlay", "tunnel_port", 0, path);
    if (!g_tunnel_port) { g_bind_hook_tried = 1; return; }
    g_bind_hook_tried = 1;
    /* The game's bind may come from either library. */
    ws2 = GetModuleHandleA("ws2_32.dll");
    wsock = GetModuleHandleA("wsock32.dll");
    if (ws2) targets[ntargets++] = (UINT_PTR)GetProcAddress(ws2, "bind");
    if (wsock) targets[ntargets++] = (UINT_PTR)GetProcAddress(wsock, "bind");
    g_bind_slot = iat_swap(targets, ntargets, (UINT_PTR)hook_bind, (UINT_PTR *)&g_bind_orig);
    if (g_bind_slot) say("bind hook: tunnel port 9103 -> %d", g_tunnel_port);
    else say("bind hook: import not patched (tunnel_port=%d)", g_tunnel_port);
}

/* Restore the patched bind IAT slot (called from unhook()): leaving
   it pointing into an unloading copy crashes the next bind. */
void bind_unhook(void) {
    iat_restore(&g_bind_slot, (UINT_PTR)g_bind_orig, "bind hook");
}

/* ---- Optional online server address ------------------------------------
   The game finds its server by looking up splitsecpclive.quazal.net, which
   resolves to 127.0.0.1 in public DNS. With server=<name or IPv4 address>
   in overlay.ini that one lookup answers with <server> instead, as a hosts
   file line would, but taking a name too. Off by default: without it the
   hosts file, the desktop app or a local server work as before. */
#define GAME_SERVER_NAME "splitsecpclive.quazal.net"
typedef struct hostent *(WSAAPI *GetHostByNameFn)(const char *);
static GetHostByNameFn g_resolve_orig;
static UINT_PTR *g_resolve_slot;
static char g_server_name[256];
static int g_resolve_hook_tried;

static struct hostent *WSAAPI hook_gethostbyname(const char *name) {
    unsigned long ip;
    if (!name || _stricmp(name, GAME_SERVER_NAME)) return g_resolve_orig(name);
    say("server: %s -> %s", name, g_server_name);
    ip = inet_addr(g_server_name);
    if (ip != INADDR_NONE) {
        /* Winsock does not promise to resolve an address given as a name. */
        static struct in_addr address;
        static char *addresses[2], *aliases[1];
        static struct hostent entry;
        address.s_addr = ip;
        addresses[0] = (char *)&address;
        entry.h_name = g_server_name;
        entry.h_aliases = aliases;
        entry.h_addrtype = AF_INET;
        entry.h_length = sizeof address;
        entry.h_addr_list = addresses;
        return &entry;
    }
    return g_resolve_orig(g_server_name);
}

void maybe_hook_resolve(void) {
    char path[MAX_PATH];
    HMODULE ws2, wsock;
    UINT_PTR targets[2];
    int ntargets = 0;
    if (g_resolve_hook_tried) return;
    g_resolve_hook_tried = 1;
    snprintf(path, sizeof path, "%s\\overlay.ini", g_dir);
    GetPrivateProfileStringA("overlay", "server", "", g_server_name, sizeof g_server_name, path);
    if (!g_server_name[0]) return;
    ws2 = GetModuleHandleA("ws2_32.dll");
    wsock = GetModuleHandleA("wsock32.dll");
    if (ws2) targets[ntargets++] = (UINT_PTR)GetProcAddress(ws2, "gethostbyname");
    if (wsock) targets[ntargets++] = (UINT_PTR)GetProcAddress(wsock, "gethostbyname");
    g_resolve_slot = iat_swap(targets, ntargets, (UINT_PTR)hook_gethostbyname, (UINT_PTR *)&g_resolve_orig);
    if (g_resolve_slot) say("server: online play goes to %s (overlay.ini)", g_server_name);
    else say("server: gethostbyname import not patched (server=%s)", g_server_name);
}

void resolve_unhook(void) {
    iat_restore(&g_resolve_slot, (UINT_PTR)g_resolve_orig, "server hook");
}
