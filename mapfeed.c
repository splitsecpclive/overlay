/* The server's solved road map, asked for and received over the race tunnel
   (server/src/mapfeed.rs has the packet layout). With server_map=1 in
   overlay.ini the game's two send functions in ws2_32.dll are hooked, only
   to learn which tunnel port it talks to: the overlay then asks that port
   from a socket of its own and reads the answer on its own thread, so the
   game's traffic and receiving are left alone. (The game receives
   overlapped, which a receive hook cannot take packets out of; and patching
   the game's import table made it crash in the menu.)

   Before any request it says hello to the server's own port, the one the
   game sends its Quazal packets to (server/src/hello.rs). A server too old
   to know the request would pass it on to the other player, but drops a
   hello; only a server that answers is asked. */
#include "overlay_internal.h"

#define PORT_FIRST 31200 /* the race tunnel's ports */
#define PORT_END 40000
#define CHUNK 1200
#define MAX_CHUNKS 48
#define HEADER 13
#define RETRY_MS 2000    /* until the first answer */
#define REFRESH_MS 10000 /* how often the server rebuilds it during a race */
#define MAX_TRIES 10     /* unanswered: a server without the feed */
#define HELLO_TRIES 5    /* unanswered: a server without the hello */
#define FEED "SSMP\x01"  /* the packet type and version asked for */
#define CARS "SSAI\x01"  /* the server's own cars */
#define CARS_MS 100      /* at most this often */
#define CARS_STALE_MS 1000
#define HAS_FEED 1
#define HAS_CARS 2

typedef int (WSAAPI *SendToFn)(SOCKET, const char *, int, int, const struct sockaddr *, int);
typedef int (WSAAPI *WsaSendToFn)(SOCKET, LPWSABUF, DWORD, LPDWORD, DWORD, const struct sockaddr *, int,
                                  LPWSAOVERLAPPED, LPWSAOVERLAPPED_COMPLETION_ROUTINE);
static SendToFn g_sendto;
static WsaSendToFn g_wsa_sendto;

#define STOLEN 6 /* the most a jmp replaces; see patch() */
#define HOOKS 2
static BYTE *g_hooked[HOOKS];
static BYTE g_saved[HOOKS][STOLEN];
static int g_stolen[HOOKS];
static BYTE *g_trampolines; /* per hook: the prologue, then a jmp back */
static int g_hook_count, g_tried;

static SRWLOCK g_lock = SRWLOCK_INIT;
static unsigned char g_parts[MAX_CHUNKS * CHUNK];
static int g_part_len[MAX_CHUNKS];
static DWORD g_id, g_have; /* the map being assembled, and the one held */
static int g_count, g_track = -1, g_answered, g_tries;
static DWORD g_asked, g_greeted;
static int g_hellos, g_supported; /* hellos sent; HAS_ bits the server answers */
static ServerCar g_cars[MAPFEED_CARS];
static int g_car_count;
static DWORD g_cars_asked, g_cars_got, g_cars_said;
static SeenCar g_seen[MAPFEED_CARS];
static int g_seen_count;
static DWORD g_seen_at;
static unsigned short g_closed[MAPFEED_CLOSED][2];
static int g_closed_count = -1; /* -1: not read yet */
static DWORD g_closed_sent;
static struct sockaddr_in g_main; /* where the hello goes */
static ServerMap g_map;

/* A new race: forget the map and ask again. */
void mapfeed_reset(void) {
    AcquireSRWLockExclusive(&g_lock);
    g_answered = g_tries = g_count = 0;
    g_asked = g_have = 0;
    g_map.n = g_map.links = 0;
    g_map.generation++;
    ReleaseSRWLockExclusive(&g_lock);
}

/* Copies the map out if it has changed since *generation. */
void mapfeed_copy(ServerMap *out, unsigned *generation) {
    AcquireSRWLockShared(&g_lock);
    if (g_map.generation != *generation) {
        *out = g_map;
        *generation = g_map.generation;
    }
    ReleaseSRWLockShared(&g_lock);
}

int mapfeed_cars(ServerCar *out) {
    AcquireSRWLockShared(&g_lock);
    int n = GetTickCount() - g_cars_got < CARS_STALE_MS ? g_car_count : 0;
    memcpy(out, g_cars, (size_t)n * sizeof *out);
    ReleaseSRWLockShared(&g_lock);
    return n;
}

void mapfeed_report(const SeenCar *cars, int n) {
    if (n > MAPFEED_CARS) n = MAPFEED_CARS;
    AcquireSRWLockExclusive(&g_lock);
    memcpy(g_seen, cars, (size_t)n * sizeof *cars);
    g_seen_count = n;
    g_seen_at = GetTickCount();
    ReleaseSRWLockExclusive(&g_lock);
}

void mapfeed_closed(const unsigned short (*links)[2], int n) {
    if (n > MAPFEED_CLOSED) n = MAPFEED_CLOSED;
    AcquireSRWLockExclusive(&g_lock);
    memcpy(g_closed, links, (size_t)n * sizeof *links);
    g_closed_count = n;
    ReleaseSRWLockExclusive(&g_lock);
}

static unsigned u16le(const unsigned char *p) { return p[0] | p[1] << 8; }

/* Under the lock: every chunk is in, so unpack the map. */
static void unpack(void) {
    int size = 0;
    for (int i = 0; i < g_count; i++) {
        if (!g_part_len[i]) return;
        /* all but the last are full, so they are already contiguous */
        if (i + 1 < g_count && g_part_len[i] != CHUNK) return;
        size += g_part_len[i];
    }
    if (size < 8) return;
    int n = (int)u16le(g_parts), links = (int)u16le(g_parts + 2);
    if (8 + n * 40 + links * 4 > size) return;
    ServerMap *m = &g_map;
    m->n = m->links = 0;
    m->track = g_track;
    memcpy(&m->matches, g_parts + 4, 4);
    const unsigned char *p = g_parts + 8;
    for (int i = 0; i < n; i++, p += 40) {
        if (m->n >= MAPFEED_NODES || u16le(p) >= MAPFEED_NODES) continue;
        ServerNode *node = &m->node[m->n++];
        node->index = (int)u16le(p);
        node->flags = p[2];
        node->confidence = p[3] / 255.0f;
        memcpy(node->origin, p + 4, 12);
        memcpy(node->a, p + 16, 12);
        memcpy(node->b, p + 28, 12);
    }
    for (int i = 0; i < links; i++, p += 4) {
        if (m->links >= MAPFEED_LINKS) break;
        m->from[m->links] = (unsigned short)u16le(p);
        m->to[m->links++] = (unsigned short)u16le(p + 2);
    }
    m->generation++;
    g_have = g_id;
    say("map feed: track %d, %d nodes, %d links from %u matches", g_track, m->n, m->links, m->matches);
}

/* The hello's answer: the entries of ours that the server answers. */
static void take_hello(const unsigned char *p, int length) {
    int count = length >= 7 ? p[6] : 0;
    AcquireSRWLockExclusive(&g_lock);
    for (int i = 0; i < count && 7 + 5 * (i + 1) <= length; i++) {
        int bit = !memcmp(p + 7 + 5 * i, FEED, 5) ? HAS_FEED : !memcmp(p + 7 + 5 * i, CARS, 5) ? HAS_CARS : 0;
        if (bit && !(g_supported & bit)) {
            g_supported |= bit;
            say("map feed: the server answers %s", bit == HAS_FEED ? "the map" : "its cars");
        }
    }
    g_hellos = HELLO_TRIES; /* answered: no more */
    ReleaseSRWLockExclusive(&g_lock);
}

static void take(const char *data, int length) {
    const unsigned char *p = (const unsigned char *)data;
    int kind = p[5], track = p[6], index = p[7], count = p[8], body = length - HEADER;
    DWORD id;
    memcpy(&id, p + 9, 4);
    AcquireSRWLockExclusive(&g_lock);
    g_answered = 1;
    if (kind == 3) {
        say("map feed: the server has no map (track %d)", track);
    } else if (kind == 2 && count > 0 && count <= MAX_CHUNKS && index < count && body > 0 && body <= CHUNK) {
        if (id != g_id || count != g_count) {
            g_id = id;
            g_count = count;
            g_track = track;
            memset(g_part_len, 0, sizeof g_part_len);
        }
        memcpy(g_parts + index * CHUNK, p + HEADER, (size_t)body);
        g_part_len[index] = body;
        if (id != g_have) unpack();
    }
    ReleaseSRWLockExclusive(&g_lock);
}

static void take_cars(const unsigned char *p, int length) {
    int count = p[6];
    if (count > MAPFEED_CARS || 7 + 36 * count > length) return;
    DWORD now = GetTickCount();
    AcquireSRWLockExclusive(&g_lock);
    g_car_count = count;
    g_cars_got = now;
    for (int i = 0; i < count; i++) {
        const unsigned char *e = p + 7 + 36 * i;
        ServerCar *c = &g_cars[i];
        memcpy(&c->pid, e, 4);
        c->node = (int)u16le(e + 4);
        memcpy(c->pos, e + 8, 12);
        memcpy(c->target, e + 20, 8);
        memcpy(&c->yaw, e + 28, 4);
        memcpy(&c->speed, e + 32, 4);
    }
    int tell = count && now - g_cars_said >= 1000;
    if (tell) g_cars_said = now;
    ReleaseSRWLockExclusive(&g_lock);
    for (int i = 0; tell && i < count; i++)
        say("server car: pid %u node %d pos %.1f %.1f %.1f yaw %.2f speed %.0f", g_cars[i].pid,
            g_cars[i].node, (double)g_cars[i].pos[0], (double)g_cars[i].pos[1], (double)g_cars[i].pos[2],
            (double)g_cars[i].yaw, (double)g_cars[i].speed);
}

static SOCKET g_own = INVALID_SOCKET;
static HANDLE g_reader;
static struct sockaddr_in g_server;

static int same_end(const struct sockaddr_in *a, const struct sockaddr_in *b) {
    return a->sin_addr.s_addr == b->sin_addr.s_addr && a->sin_port == b->sin_port;
}

/* Blocks on our socket; closing it (mapfeed_unhook) ends it. */
static DWORD WINAPI reader(void *arg) {
    SOCKET s = (SOCKET)arg;
    char buf[2048];
    for (;;) {
        struct sockaddr_in from;
        int fromlen = sizeof from;
        int got = recvfrom(s, buf, sizeof buf, 0, (struct sockaddr *)&from, &fromlen);
        if (got < 0) {
            int error = WSAGetLastError();
            /* an ICMP answer to an earlier send, or an oversized datagram */
            if (error == WSAECONNRESET || error == WSAEMSGSIZE) continue;
            return 0;
        }
        if (got >= HEADER && !memcmp(buf, FEED, 5) && same_end(&from, &g_server))
            take(buf, got);
        else if (got >= 7 && !memcmp(buf, CARS "\x02", 6) && same_end(&from, &g_server))
            take_cars((const unsigned char *)buf, got);
        else if (got >= 7 && !memcmp(buf, "SSHI\x01\x02", 6) && same_end(&from, &g_main))
            take_hello((const unsigned char *)buf, got);
    }
}

/* Under the lock: our socket, made when first needed. */
static SOCKET own_socket(void) {
    if (g_own == INVALID_SOCKET) g_own = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    return g_own;
}

/* Sends from our socket, then reads it: the send gives it its port. */
static void send_own(SOCKET s, const char *data, int length, const struct sockaddr_in *to) {
    g_sendto(s, data, length, 0, (const struct sockaddr *)to, sizeof *to);
    if (!g_reader) g_reader = CreateThread(NULL, 0, reader, (void *)s, 0, NULL);
}

/* The game sent the server a Quazal packet: say hello there, a few times at
   most. A different address is a different server, to be asked afresh. */
static void greet(const struct sockaddr_in *to) {
    DWORD now = GetTickCount();
    SOCKET s = INVALID_SOCKET;
    AcquireSRWLockExclusive(&g_lock);
    if (to->sin_addr.s_addr != g_main.sin_addr.s_addr) {
        g_main = *to;
        g_hellos = g_supported = 0;
        g_greeted = 0;
    }
    if (g_hellos < HELLO_TRIES && (!g_greeted || now - g_greeted >= RETRY_MS)) {
        g_greeted = now;
        g_hellos++;
        g_main = *to;
        s = own_socket();
    }
    ReleaseSRWLockExclusive(&g_lock);
    if (s != INVALID_SOCKET) send_own(s, "SSHI\x01\x01\x02" FEED CARS, 17, to);
}

/* When the game sends to the race tunnel: the request, until the map is in.
   Repeated while the race goes on, as the map is rebuilt; no timer of its
   own. */
static void maybe_ask(const struct sockaddr_in *to) {
    int port = ntohs(to->sin_port);
    if (port < PORT_FIRST || port >= PORT_END) return;
    DWORD now = GetTickCount();
    SOCKET s = INVALID_SOCKET;
    struct sockaddr_in server = {0};
    AcquireSRWLockExclusive(&g_lock);
    DWORD have = g_have;
    int cars = (g_supported & HAS_CARS) && g_tries && now - g_cars_asked >= CARS_MS;
    if (cars) g_cars_asked = now;
    SOCKET cars_socket = cars ? own_socket() : INVALID_SOCKET;
    struct sockaddr_in cars_to = g_server;
    char ask[6 + 29 * MAPFEED_CARS] = CARS "\x01";
    int asked = 6;
    for (int i = 0; cars && now - g_seen_at < CARS_STALE_MS && i < g_seen_count; i++, asked += 29) {
        ask[asked] = (char)g_seen[i].slot;
        memcpy(ask + asked + 1, g_seen[i].name, 16);
        memcpy(ask + asked + 17, g_seen[i].pos, 12);
    }
    if ((g_supported & HAS_FEED) && (g_answered || g_tries < MAX_TRIES) &&
        (!g_asked || now - g_asked >= (have ? REFRESH_MS : RETRY_MS))) {
        g_asked = now;
        /* one port per race: chunks and retries must not mix two */
        if (!g_tries++) g_server = *to;
        s = own_socket();
        server = g_server;
    }
    char shut[6 + sizeof g_closed] = CARS "\x03";
    int shut_len = 0;
    if (cars && g_closed_count >= 0 && now - g_closed_sent >= 1000) {
        g_closed_sent = now;
        shut_len = 6 + g_closed_count * (int)sizeof g_closed[0];
        memcpy(shut + 6, g_closed, (size_t)shut_len - 6);
    }
    ReleaseSRWLockExclusive(&g_lock);
    if (cars_socket != INVALID_SOCKET) send_own(cars_socket, ask, asked, &cars_to);
    if (cars_socket != INVALID_SOCKET && shut_len) send_own(cars_socket, shut, shut_len, &cars_to);
    if (s == INVALID_SOCKET) return;
    char request[10] = "SSMP\x01\x01";
    memcpy(request + 6, &have, 4);
    send_own(s, request, sizeof request, &server);
}

/* What the game just sent, by its first two bytes: PRUDP from its client
   port to the server's (0x3F 0x31) only ever goes to the server. */
static void seen(const char *data, int length, const struct sockaddr *to, int tolen) {
    if (!to || tolen < (int)sizeof(struct sockaddr_in) || to->sa_family != AF_INET || !g_sendto) return;
    if (data && length >= 2 && (unsigned char)data[0] == 0x3F && (unsigned char)data[1] == 0x31)
        greet((const struct sockaddr_in *)to);
    else
        maybe_ask((const struct sockaddr_in *)to);
}

static int WSAAPI hook_sendto(SOCKET s, const char *buf, int len, int flags, const struct sockaddr *to, int tolen) {
    int result = g_sendto(s, buf, len, flags, to, tolen);
    int error = WSAGetLastError();
    seen(buf, len, to, tolen);
    WSASetLastError(error);
    return result;
}

static int WSAAPI hook_wsa_sendto(SOCKET s, LPWSABUF bufs, DWORD n, LPDWORD sent, DWORD flags,
                                  const struct sockaddr *to, int tolen, LPWSAOVERLAPPED over,
                                  LPWSAOVERLAPPED_COMPLETION_ROUTINE done) {
    int result = g_wsa_sendto(s, bufs, n, sent, flags, to, tolen, over, done);
    int error = WSAGetLastError();
    seen(n ? bufs[0].buf : NULL, n ? (int)bufs[0].len : 0, to, tolen);
    WSASetLastError(error);
    return result;
}

/* Redirects a ws2_32 function to `hook`; *orig then calls the real one.
   Windows' begins `mov edi, edi; push ebp; mov ebp, esp` (five bytes); Wine's
   builtins begin `push ebp; mov ebp, esp; sub esp, n` or `push ebp; mov ecx, n`
   (six). Neither holds anything position-dependent, so a trampoline can run it
   elsewhere. Anything else is left alone. */
static void patch(HMODULE module, const char *name, void *hook, void **orig) {
    BYTE *f = (BYTE *)GetProcAddress(module, name);
    DWORD old;
    int hotpatch = f && !memcmp(f, "\x8B\xFF\x55\x8B\xEC", 5);
    int framed = f && f[0] == 0x55 && f[1] == 0x89 && f[2] == 0xE5 && f[3] == 0x83 && f[4] == 0xEC;
    int counted = f && f[0] == 0x55 && f[1] == 0xB9;
    if (!hotpatch && !framed && !counted) {
        say("map feed: %s does not start as expected, not hooked", name);
        return;
    }
    if (g_hook_count >= HOOKS || !g_trampolines) return;
    int stolen = hotpatch ? 5 : STOLEN;
    BYTE *t = g_trampolines + 16 * g_hook_count;
    memcpy(t, f, (size_t)stolen);
    t[stolen] = 0xE9;
    *(LONG *)(t + stolen + 1) = (LONG)((f + stolen) - (t + stolen + 5));
    FlushInstructionCache(GetCurrentProcess(), t, 16);
    if (!VirtualProtect(f, (size_t)stolen, PAGE_EXECUTE_READWRITE, &old)) return;
    *orig = t; /* before the jmp goes in: a call may come at once */
    memcpy(g_saved[g_hook_count], f, (size_t)stolen);
    g_stolen[g_hook_count] = stolen;
    g_hooked[g_hook_count++] = f;
    BYTE jump[STOLEN] = {0xE9, 0, 0, 0, 0, 0x90};
    *(LONG *)(jump + 1) = (LONG)((BYTE *)hook - (f + 5));
    memcpy(f, jump, (size_t)stolen);
    VirtualProtect(f, (size_t)stolen, old, &old);
    FlushInstructionCache(GetCurrentProcess(), f, (size_t)stolen);
    say("map feed: hooked %s", name);
}

void maybe_hook_mapfeed(void) {
    if (g_tried) return;
    g_tried = 1;
    char path[MAX_PATH];
    snprintf(path, sizeof path, "%s\\overlay.ini", g_dir);
    if (!GetPrivateProfileIntA("overlay", "server_map", 0, path)) return;
    HMODULE m = GetModuleHandleA("ws2_32.dll");
    g_trampolines = VirtualAlloc(NULL, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!m || !g_trampolines) return;
    patch(m, "sendto", (void *)hook_sendto, (void **)&g_sendto);
    patch(m, "WSASendTo", (void *)hook_wsa_sendto, (void **)&g_wsa_sendto);
}

/* The trampolines stay: a call may still be inside one. */
void mapfeed_unhook(void) {
    while (g_hook_count) {
        DWORD old;
        BYTE *f = g_hooked[--g_hook_count];
        size_t stolen = (size_t)g_stolen[g_hook_count];
        if (VirtualProtect(f, stolen, PAGE_EXECUTE_READWRITE, &old)) {
            memcpy(f, g_saved[g_hook_count], stolen);
            VirtualProtect(f, stolen, old, &old);
            FlushInstructionCache(GetCurrentProcess(), f, stolen);
        }
    }
    if (g_own != INVALID_SOCKET) closesocket(g_own);
    g_own = INVALID_SOCKET;
    if (g_reader) {
        WaitForSingleObject(g_reader, 2000);
        CloseHandle(g_reader);
        g_reader = NULL;
    }
}
