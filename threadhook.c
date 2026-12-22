/* Dev diagnostics: log every thread created in the game process (by any
   module: the exe, the CRT, the driver) with the caller that asked for
   it - so a thread-count creep can be traced to the code responsible.
     - kernelbase!CreateThread and kernelbase!CreateRemoteThreadEx, hooked
       at the exports themselves (their hotpatch padding), so every caller
       is seen, including ones that bind to the function without going
       through a kernel32 import slot. The jump enters with the game's
       return address on top of the stack, so the caller is named exactly.
       (Live 2026-12-14: the pair threads come through CreateRemoteThreadEx
       from the game, not through CreateThread.)
     - NtCreateThreadEx at the IAT level, for the NT path; here the
       immediate caller is kernelbase, so the stack is walked for the first
       SplitSecond.exe frame instead (never the start routine itself).
   Also a minidump writer for unhandled exceptions, so a crash leaves a
   dump to read (WER's LocalDumps wrote nothing for the exit crash).
   Development builds only; the release build compiles this to nothing. */
#include "overlay_internal.h"

#ifdef OVERLAY_DEV
#include <intrin.h>
#include <tlhelp32.h>
#include <dbghelp.h>

typedef HANDLE(WINAPI *CreateThreadFn)(LPSECURITY_ATTRIBUTES, SIZE_T, LPTHREAD_START_ROUTINE,
                                       LPVOID, DWORD, LPDWORD);
typedef HANDLE(WINAPI *CreateRemoteThreadExFn)(HANDLE, LPSECURITY_ATTRIBUTES, SIZE_T,
                                               LPTHREAD_START_ROUTINE, LPVOID, DWORD, PVOID, LPDWORD);
typedef LONG(NTAPI *NtCreateThreadExFn)(PHANDLE, ACCESS_MASK, PVOID, HANDLE, PVOID, PVOID, ULONG,
                                         SIZE_T, SIZE_T, SIZE_T, PVOID);

#define TH_MAX 64
#define TH_LOG_MAX 4000
#define TH_CT 0
#define TH_CRTE 1
static UINT_PTR g_game_lo, g_game_hi;
static CreateThreadFn g_ct_orig;
static CreateRemoteThreadExFn g_crte_orig;
/* kernelbase exports hooked in place: the function, and its 5 padding bytes */
static BYTE *g_xp_fn[2];
static BYTE g_xp_pre[2][5];
static NtCreateThreadExFn g_ntcte_orig;
static void **g_slots[TH_MAX];
static UINT_PTR g_slot_orig[TH_MAX];
static int g_n;
static int g_logged;
static HMODULE g_self;

static void th_name(void *addr, char *name, size_t cap, unsigned long *rva) {
    HMODULE m = NULL;
    *rva = 0;
    snprintf(name, cap, "0x%08lx", (unsigned long)(UINT_PTR)addr);
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                               GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           (LPCSTR)addr, &m) && m) {
        char full[MAX_PATH];
        char *slash;
        GetModuleFileNameA(m, full, sizeof full);
        slash = strrchr(full, '\\');
        snprintf(name, cap, "%s", slash ? slash + 1 : full);
        *rva = (unsigned long)((BYTE *)addr - (BYTE *)m);
    }
}

static int th_in_game(UINT_PTR a) {
    return a >= g_game_lo && a < g_game_hi;
}

/* The first frame on the stack inside the game: the exe image plus the
   section SecuROM maps above it (the worker start routines at
   0x1653dc0 live there, so the pool manager does too). Driver frames
   push the game's frame deep, hence the wide scan. The start routine
   itself sits on the same stack as an argument, so it is skipped. */
/* The stack's high-water address (TEB NtTib.StackBase): the scans below
   must not run past it, or a thread with little stack left faults on the
   guard page (live 2026-12-14: AV in th_game_stack at boot). */
static UINT_PTR th_stack_top(void) {
    return (UINT_PTR)__readfsdword(4);
}

static UINT_PTR th_game_caller(void *start) {
    void **sp = (void **)_AddressOfReturnAddress();
    UINT_PTR top = th_stack_top();
    int i;
    for (i = 1; i < 512 && (UINT_PTR)(sp + i) < top; i++) {
        UINT_PTR v = (UINT_PTR)sp[i];
        if (v != (UINT_PTR)start && th_in_game(v)) return v;
    }
    return 0;
}

/* Up to `max` distinct game-range values on the stack, nearest first. For
   the export hooks the game's frame sits behind a kernel32 wrapper frame,
   and a data word can precede the real return address; logging the first
   few lets a later disassembly at each candidate settle which one is the
   actual caller. */
static int th_game_stack(void *start, UINT_PTR *out, int max) {
    void **sp = (void **)_AddressOfReturnAddress();
    UINT_PTR top = th_stack_top();
    int i, n = 0;
    for (i = 1; i < 512 && n < max && (UINT_PTR)(sp + i) < top; i++) {
        UINT_PTR v = (UINT_PTR)sp[i];
        int j, dup = 0;
        if (v == (UINT_PTR)start || !th_in_game(v)) continue;
        for (j = 0; j < n; j++)
            if (out[j] == v) dup = 1;
        if (!dup) out[n++] = v;
    }
    return n;
}

static void th_log(const char *via, void *start, void *ret) {
    char who[64];
    unsigned long rva;
    UINT_PTR game;
    if (g_logged >= TH_LOG_MAX) return;
    {
        HMODULE m = NULL;
        if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                   GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                               (LPCSTR)ret, &m) &&
            m == g_self)
            return; /* our own threads */
    }
    g_logged++;
    th_name(ret, who, sizeof who, &rva);
    game = th_in_game((UINT_PTR)ret) ? (UINT_PTR)ret : th_game_caller(start);
    if (game) {
        UINT_PTR extra[3];
        int n = th_game_stack(start, extra, 3), i;
        char tail[64] = "";
        for (i = 1; i < n; i++)
            snprintf(tail + strlen(tail), sizeof tail - strlen(tail), (i == 1 ? " also +0x%lx" : ",+0x%lx"),
                     (unsigned long)(extra[i] - g_game_lo));
        say("thread: %s start %p caller %s+0x%lx game+0x%lx%s", via, start, who, rva,
            (unsigned long)(game - g_game_lo), tail);
    } else
        say("thread: %s start %p caller %s+0x%lx", via, start, who, rva);
}

static HANDLE WINAPI hook_create_thread(LPSECURITY_ATTRIBUTES sa, SIZE_T stack, LPTHREAD_START_ROUTINE fn,
                                        LPVOID param, DWORD flags, LPDWORD id) {
    th_log("CreateThread", (void *)fn, _ReturnAddress());
    return g_ct_orig ? g_ct_orig(sa, stack, fn, param, flags, id) : NULL;
}

/* Set while our CreateRemoteThreadEx hook is inside the real call: the
   NtCreateThreadEx underneath it is the same thread, already logged. */
static __declspec(thread) int th_in_export;

static HANDLE WINAPI hook_create_remote_thread_ex(HANDLE proc, LPSECURITY_ATTRIBUTES sa, SIZE_T stack,
                                                  LPTHREAD_START_ROUTINE fn, LPVOID param, DWORD flags,
                                                  PVOID attrs, LPDWORD id) {
    HANDLE h;
    th_log("CreateRemoteThreadEx", (void *)fn, _ReturnAddress());
    if (!g_crte_orig) return NULL;
    th_in_export++;
    h = g_crte_orig(proc, sa, stack, fn, param, flags, attrs, id);
    th_in_export--;
    return h;
}

static LONG NTAPI hook_nt_create_thread_ex(PHANDLE h, ACCESS_MASK acc, PVOID oa, HANDLE proc, PVOID start,
                                           PVOID param, ULONG flags, SIZE_T zero, SIZE_T stack,
                                           SIZE_T maxstack, PVOID list) {
    if (!th_in_export) th_log("NtCreateThreadEx", start, _ReturnAddress());
    return g_ntcte_orig ? g_ntcte_orig(h, acc, oa, proc, start, param, flags, zero, stack, maxstack, list)
                        : -1;
}

/* Point every import slot in every module (but this one) that holds
   `target` at `replace`, remembering them for thread_unhook. */
static void th_patch(UINT_PTR target, void *replace, UINT_PTR *patched) {
    HANDLE snap;
    MODULEENTRY32 me;
    if (!target) return;
    snap = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE, GetCurrentProcessId());
    if (snap == INVALID_HANDLE_VALUE) return;
    me.dwSize = sizeof me;
    if (Module32First(snap, &me)) {
        do {
            BYTE *base = (BYTE *)me.modBaseAddr;
            IMAGE_DOS_HEADER *dos = (IMAGE_DOS_HEADER *)base;
            IMAGE_NT_HEADERS *nt;
            IMAGE_IMPORT_DESCRIPTOR *desc;
            DWORD dir;
            if (!base || base == (BYTE *)g_self) continue;
            if (dos->e_magic != IMAGE_DOS_SIGNATURE) continue;
            nt = (IMAGE_NT_HEADERS *)(base + dos->e_lfanew);
            if (nt->Signature != IMAGE_NT_SIGNATURE) continue;
            dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT].VirtualAddress;
            if (!dir) continue;
            desc = (IMAGE_IMPORT_DESCRIPTOR *)(base + dir);
            for (; desc->Name; desc++) {
                IMAGE_THUNK_DATA *ft;
                DWORD old;
                if (!desc->FirstThunk) continue;
                ft = (IMAGE_THUNK_DATA *)(base + desc->FirstThunk);
                for (; ft->u1.Function; ft++) {
                    if (ft->u1.Function != target) continue;
                    if (g_n >= TH_MAX) break;
                    if (!VirtualProtect(&ft->u1.Function, sizeof ft->u1.Function, PAGE_READWRITE, &old))
                        continue;
                    g_slots[g_n] = (void **)&ft->u1.Function;
                    g_slot_orig[g_n] = target;
                    g_n++;
                    InterlockedExchangePointer((void *volatile *)&ft->u1.Function, replace);
                    VirtualProtect(&ft->u1.Function, sizeof ft->u1.Function, old, &old);
                    (*patched)++;
                }
            }
        } while (Module32Next(snap, &me));
    }
    CloseHandle(snap);
}

/* A kernelbase export (32-bit, under WOW64) with the hotpatch layout: five
   padding bytes before the function, then `mov edi, edi`. Hook it the usual
   way: a 5-byte jump in the padding, and a short jump back at the
   function's start. Callers reach the hook with their own return address
   on the stack; the trampoline runs the two displaced bytes and continues
   at fn+2 with the arguments untouched. */
static int th_hook_export(const char *name, int slot, void *hook, void **orig) {
    static const BYTE head_want[2] = {0x8B, 0xFF};
    HMODULE kb = GetModuleHandleA("kernelbase.dll");
    BYTE *fn = kb ? (BYTE *)(void *)GetProcAddress(kb, name) : NULL;
    BYTE pre[5], head[2];
    BYTE *tramp;
    DWORD old;
    int i;
    if (!fn) return 0;
    if (!peek((DWORD)(UINT_PTR)(fn - 5), pre, sizeof pre) || !peek((DWORD)(UINT_PTR)fn, head, sizeof head) ||
        memcmp(head, head_want, sizeof head_want)) {
        say("thread log: kernelbase %s at %p: no hotpatch start, not hooked", name, fn);
        return 0;
    }
    for (i = 0; i < 5; i++) {
        if (pre[i] != 0x90 && pre[i] != 0xCC) {
            say("thread log: kernelbase %s padding %02x %02x %02x %02x %02x: not hooked", name, pre[0],
                pre[1], pre[2], pre[3], pre[4]);
            return 0;
        }
    }
    tramp = VirtualAlloc(NULL, 16, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!tramp) return 0;
    tramp[0] = 0x8B;
    tramp[1] = 0xFF;
    tramp[2] = 0xE9;
    *(LONG *)(tramp + 3) = (LONG)((fn + 2) - (tramp + 7));
    *orig = tramp;
    if (!VirtualProtect(fn - 5, 7, PAGE_EXECUTE_READWRITE, &old)) return 0;
    memcpy(g_xp_pre[slot], fn - 5, 5);
    g_xp_fn[slot] = fn;
    fn[-5] = 0xE9;
    *(LONG *)(fn - 4) = (LONG)((BYTE *)hook - fn);
    *(volatile WORD *)fn = 0xF9EB; /* jmp short fn-5 */
    VirtualProtect(fn - 5, 7, old, &old);
    FlushInstructionCache(GetCurrentProcess(), fn - 5, 7);
    return 1;
}

/* Dev bisect switch: `threadhook = 0` in overlay.ini leaves the export
   hooks out entirely (the log line below still prints at install, so a
   negative test is trustworthy). Live 2026-12-14: with this build loaded
   the game's pool spawns spinning worker pairs even with auto-drive off
   and the car stationary, while the same race with no overlay at all
   stays clean - this tells whether the thread hook is the trigger. */
static int th_switch_on(const char *key) {
    char path[MAX_PATH];
    snprintf(path, sizeof path, "%s\\overlay.ini", g_dir);
    return GetPrivateProfileIntA("overlay", key, 1, path) != 0;
}

void maybe_hook_threads(void) {
    HMODULE ntdll, exe;
    IMAGE_DOS_HEADER *dos;
    IMAGE_NT_HEADERS *nt;
    UINT_PTR nt_slots = 0;
    int ct, crte;
    if (g_n || g_xp_fn[TH_CT] || g_xp_fn[TH_CRTE]) return;
    if (!th_switch_on("threadhook")) {
        say("thread log: disabled by overlay.ini (threadhook=0)");
        return;
    }
    GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                           GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       (LPCSTR)&maybe_hook_threads, &g_self);
    exe = GetModuleHandleA(NULL);
    dos = (IMAGE_DOS_HEADER *)exe;
    if (exe && dos->e_magic == IMAGE_DOS_SIGNATURE) {
        nt = (IMAGE_NT_HEADERS *)((BYTE *)exe + dos->e_lfanew);
        if (nt->Signature == IMAGE_NT_SIGNATURE) {
            g_game_lo = (UINT_PTR)exe;
            /* image + the mapped section above it (see th_game_caller) */
            g_game_hi = (UINT_PTR)exe + 0x1E00000u;
        }
    }
    ntdll = GetModuleHandleA("ntdll.dll");
    g_ntcte_orig = ntdll ? (NtCreateThreadExFn)(void *)GetProcAddress(ntdll, "NtCreateThreadEx") : NULL;
    ct = th_hook_export("CreateThread", TH_CT, (void *)hook_create_thread, (void **)&g_ct_orig);
    crte = th_hook_export("CreateRemoteThreadEx", TH_CRTE, (void *)hook_create_remote_thread_ex,
                          (void **)&g_crte_orig);
    th_patch((UINT_PTR)g_ntcte_orig, (void *)hook_nt_create_thread_ex, &nt_slots);
    say("thread log: kernelbase CreateThread %s, CreateRemoteThreadEx %s, NtCreateThreadEx %lu slots, "
        "game %p..%p",
        ct ? "hooked" : "not hooked", crte ? "hooked" : "not hooked", (unsigned long)nt_slots,
        (void *)g_game_lo, (void *)g_game_hi);
}

static void *g_crash_first; /* the vectored handler below */

void thread_unhook(void) {
    DWORD old;
    int i, s;
    if (g_crash_first) RemoveVectoredExceptionHandler(g_crash_first);
    g_crash_first = NULL;
    for (i = g_n - 1; i >= 0; i--) {
        if (g_slots[i] && VirtualProtect(g_slots[i], 4, PAGE_READWRITE, &old)) {
            InterlockedExchangePointer((void *volatile *)g_slots[i], (void *)g_slot_orig[i]);
            VirtualProtect(g_slots[i], 4, old, &old);
        }
    }
    g_n = 0;
    for (s = 0; s < 2; s++) {
        BYTE *fn = g_xp_fn[s];
        if (fn && VirtualProtect(fn - 5, 7, PAGE_EXECUTE_READWRITE, &old)) {
            *(volatile WORD *)fn = 0xFF8B; /* mov edi, edi, first */
            memcpy(fn - 5, g_xp_pre[s], 5);
            VirtualProtect(fn - 5, 7, old, &old);
            FlushInstructionCache(GetCurrentProcess(), fn - 5, 7);
            g_xp_fn[s] = NULL;
        }
    }
}

/* Unhandled exceptions write a minidump next to the overlay (dev builds):
   the faulting thread's context, every thread's stack, and the module
   list. The exception then goes on to WER as before. */
static LONG WINAPI th_crash_filter(EXCEPTION_POINTERS *ep) {
    typedef BOOL(WINAPI * WriteDumpFn)(HANDLE, DWORD, HANDLE, MINIDUMP_TYPE,
                                       const MINIDUMP_EXCEPTION_INFORMATION *,
                                       const MINIDUMP_USER_STREAM_INFORMATION *,
                                       const MINIDUMP_CALLBACK_INFORMATION *);
    static volatile LONG busy;
    SYSTEMTIME st;
    char path[MAX_PATH];
    HMODULE dbg;
    WriteDumpFn write_dump;
    MINIDUMP_EXCEPTION_INFORMATION mei;
    HANDLE file;
    if (InterlockedExchange(&busy, 1)) return EXCEPTION_CONTINUE_SEARCH;
    say("crash: unhandled exception 0x%08lx at %p", (unsigned long)ep->ExceptionRecord->ExceptionCode,
        ep->ExceptionRecord->ExceptionAddress);
    dbg = LoadLibraryA("dbghelp.dll");
    write_dump = dbg ? (WriteDumpFn)(void *)GetProcAddress(dbg, "MiniDumpWriteDump") : NULL;
    if (!write_dump) {
        say("crash: dbghelp unavailable, no dump");
        return EXCEPTION_CONTINUE_SEARCH;
    }
    GetLocalTime(&st);
    snprintf(path, sizeof path, "%s\\crash-%02d%02d%02d.dmp", g_dir, st.wHour, st.wMinute, st.wSecond);
    file = CreateFileA(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) {
        say("crash: cannot create %s (error %lu)", path, GetLastError());
        return EXCEPTION_CONTINUE_SEARCH;
    }
    mei.ThreadId = GetCurrentThreadId();
    mei.ExceptionPointers = ep;
    mei.ClientPointers = FALSE;
    if (write_dump(GetCurrentProcess(), GetCurrentProcessId(), file,
                   /* all memory: a corrupted object is only understood with
                                      what surrounds it */
                   (MINIDUMP_TYPE)(MiniDumpWithFullMemory | MiniDumpWithThreadInfo |
                                   MiniDumpWithUnloadedModules),
                   &mei, NULL, NULL))
        say("crash: dump written to %s", path);
    else
        say("crash: dump failed (error %lu)", GetLastError());
    CloseHandle(file);
    return EXCEPTION_CONTINUE_SEARCH;
}

/* The registers, and every value on the stack that follows a call in the
   game's code: roughly the call chain, without symbols. */
static void th_say_stack(const CONTEXT *c, UINT_PTR base) {
    MEMORY_BASIC_INFORMATION m;
    const UINT_PTR *sp = (const UINT_PTR *)c->Esp, *end;
    char line[256];
    int used = 0, found = 0;
    say("crash: eax %08lx ebx %08lx ecx %08lx edx %08lx esi %08lx edi %08lx ebp %08lx esp %08lx", c->Eax, c->Ebx,
        c->Ecx, c->Edx, c->Esi, c->Edi, c->Ebp, c->Esp);
    if (!VirtualQuery(sp, &m, sizeof m)) return;
    end = (const UINT_PTR *)((const BYTE *)m.BaseAddress + m.RegionSize);
    for (; sp < end && sp < (const UINT_PTR *)c->Esp + 2048 && found < 32; sp++) {
        const BYTE *r = (const BYTE *)*sp;
        /* the game's .text; call rel32, or call through a register or memory */
        if (*sp < base + 0x1007 || *sp >= base + 0x79b000) continue;
        if (!(r[-5] == 0xE8 || (r[-2] == 0xFF && (r[-1] & 0xF8) == 0xD0) ||
              (r[-3] == 0xFF && (r[-2] & 0xF8) == 0x50) || (r[-6] == 0xFF && (r[-5] & 0xF8) == 0x90)))
            continue;
        used += snprintf(line + used, sizeof line - (size_t)used, " %lx", (unsigned long)(*sp - base));
        if (++found % 8 == 0) {
            say("crash: stack%s", line);
            used = 0;
        }
    }
    if (used) say("crash: stack%s", line);
}

/* The unhandled filter above can be replaced by the game's own, which left a
   crash with no address at all. A vectored handler sees every access
   violation first, handled or not, so only those in the game's image are
   logged, and only the first of each address. */
static LONG WINAPI th_crash_first(EXCEPTION_POINTERS *ep) {
    static UINT_PTR seen[32];
    static int used;
    const EXCEPTION_RECORD *r = ep->ExceptionRecord;
    UINT_PTR at = (UINT_PTR)r->ExceptionAddress;
    UINT_PTR base = (UINT_PTR)GetModuleHandleA(NULL);
    int i;
    if (r->ExceptionCode != EXCEPTION_ACCESS_VIOLATION || at < base || at >= base + 0x2000000)
        return EXCEPTION_CONTINUE_SEARCH;
    for (i = 0; i < used && seen[i] != at; i++) {}
    if (i < used || used >= 32) return EXCEPTION_CONTINUE_SEARCH;
    seen[used++] = at;
    say("crash: access violation at game+0x%lx %s address %08lx", (unsigned long)(at - base),
        r->ExceptionInformation[0] ? "writing" : "reading", (unsigned long)r->ExceptionInformation[1]);
    th_say_stack(ep->ContextRecord, base);
    /* The game's own filter replaces ours, so the dump is written here, for
       the first such violation only (the filter runs once). */
    th_crash_filter(ep);
    return EXCEPTION_CONTINUE_SEARCH;
}

void maybe_hook_crash_dump(void) {
    if (!th_switch_on("crashdump")) {
        say("crash: dump filter disabled by overlay.ini (crashdump=0)");
        return;
    }
    SetUnhandledExceptionFilter(th_crash_filter);
    if (!g_crash_first) g_crash_first = AddVectoredExceptionHandler(1, th_crash_first);
}
#else
void maybe_hook_threads(void) {}
void thread_unhook(void) {}
void maybe_hook_crash_dump(void) {}
#endif
