/* Extracted from overlay.c; see overlay_internal.h for the parts
   shared with the rest of the overlay. */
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

void maybe_hook_bind(void) {
    char path[MAX_PATH];
    HMODULE base, ws2, wsock;
    IMAGE_DOS_HEADER *dos;
    IMAGE_NT_HEADERS *nt;
    IMAGE_IMPORT_DESCRIPTOR *desc;
    UINT_PTR targets[2];
    int ntargets = 0, i;
    if (g_bind_hook_tried) return;
    snprintf(path, sizeof path, "%s\\overlay.ini", g_dir);
    g_tunnel_port = GetPrivateProfileIntA("overlay", "tunnel_port", 0, path);
    if (!g_tunnel_port) { g_bind_hook_tried = 1; return; }
    g_bind_hook_tried = 1;
    /* The game imports bind from wsock32 (and may reference it by
       ordinal or through a bound IAT with no usable name table), so
       match IAT slots by the resolved bind addresses instead. */
    ws2 = GetModuleHandleA("ws2_32.dll");
    wsock = GetModuleHandleA("wsock32.dll");
    if (ws2) targets[ntargets++] = (UINT_PTR)GetProcAddress(ws2, "bind");
    if (wsock) targets[ntargets++] = (UINT_PTR)GetProcAddress(wsock, "bind");
    base = GetModuleHandleA(NULL);
    dos = (IMAGE_DOS_HEADER *)base;
    if (!base || dos->e_magic != IMAGE_DOS_SIGNATURE) return;
    nt = (IMAGE_NT_HEADERS *)((BYTE *)base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return;
    desc = (IMAGE_IMPORT_DESCRIPTOR *)((BYTE *)base +
        nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT].VirtualAddress);
    for (; desc->Name; desc++) {
        IMAGE_THUNK_DATA *ft;
        if (!desc->FirstThunk) continue;
        ft = (IMAGE_THUNK_DATA *)((BYTE *)base + desc->FirstThunk);
        for (; ft->u1.Function; ft++) {
            uintptr_t slot = ft->u1.Function;
            DWORD old;
            for (i = 0; i < ntargets; i++)
                if (slot == targets[i] && slot != (UINT_PTR)hook_bind) break;
            if (i == ntargets) continue;
            g_bind_orig = (BindFn)slot;
            g_bind_slot = (UINT_PTR *)&ft->u1.Function;
            if (!VirtualProtect(&ft->u1.Function, sizeof ft->u1.Function, PAGE_READWRITE, &old)) {
                say("bind hook: IAT not writable");
                return;
            }
            ft->u1.Function = (UINT_PTR)hook_bind;
            VirtualProtect(&ft->u1.Function, sizeof ft->u1.Function, old, &old);
            say("bind hook: tunnel port 9103 -> %d", g_tunnel_port);
            return;
        }
    }
    say("bind hook: bind import not found (tunnel_port=%d)", g_tunnel_port);
}

/* Restore the patched bind IAT slot (called from unhook()): leaving
   it pointing into an unloading copy crashes the next bind. */
void bind_unhook(void) {
    DWORD old;
    if (!g_bind_slot || !g_bind_orig) return;
    if (VirtualProtect(g_bind_slot, sizeof(UINT_PTR), PAGE_READWRITE, &old)) {
        *g_bind_slot = (UINT_PTR)g_bind_orig;
        VirtualProtect(g_bind_slot, sizeof(UINT_PTR), old, &old);
        say("bind hook: IAT restored");
    }
    g_bind_slot = NULL;
}

