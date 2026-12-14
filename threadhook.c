/* Dev diagnostics: log every thread created in the game process (by any
   module: the exe, the CRT, the driver) with the caller that asked for
   it - so a thread-count creep can be traced to the code responsible.
   Two paths are hooked at the IAT level, like bindhook:
     - CreateThread (the CRT's _beginthreadex and direct callers)
     - NtCreateThreadEx (the NT path, used for pooled/worker threads);
       here the immediate caller is often kernelbase, so the stack is
       walked for the first SplitSecond.exe frame as well.
   Development builds only; the release build compiles this to nothing. */
#include "overlay_internal.h"

#ifdef OVERLAY_DEV
#include <intrin.h>
#include <tlhelp32.h>

typedef HANDLE(WINAPI *CreateThreadFn)(LPSECURITY_ATTRIBUTES, SIZE_T, LPTHREAD_START_ROUTINE,
                                       LPVOID, DWORD, LPDWORD);
typedef LONG(NTAPI *NtCreateThreadExFn)(PHANDLE, ACCESS_MASK, PVOID, HANDLE, PVOID, PVOID, ULONG,
                                        SIZE_T, SIZE_T, SIZE_T, PVOID);

#define TH_MAX 64
static UINT_PTR g_game_lo, g_game_hi;
static CreateThreadFn g_ct_orig;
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

/* The first frame on the stack inside the game: the exe image plus the
   section SecuROM maps above it (the worker start routines at
   0x1653dc0 live there, so the pool manager does too). Driver frames
   push the game's frame deep, hence the wide scan. */
static UINT_PTR th_game_caller(void) {
    void **sp = (void **)_AddressOfReturnAddress();
    int i;
    for (i = 1; i < 512; i++) {
        UINT_PTR v = (UINT_PTR)sp[i];
        if (v >= g_game_lo && v < g_game_hi) return v;
    }
    return 0;
}

static void th_log(const char *via, void *start, void *ret) {
    char who[64];
    unsigned long rva;
    UINT_PTR game;
    if (g_logged >= 400) return;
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
    game = th_game_caller();
    if (game)
        say("thread: %s start %p caller %s+0x%lx game+0x%lx", via, start, who, rva,
            (unsigned long)(game - g_game_lo));
    else
        say("thread: %s start %p caller %s+0x%lx", via, start, who, rva);
}

static HANDLE WINAPI hook_create_thread(LPSECURITY_ATTRIBUTES sa, SIZE_T stack, LPTHREAD_START_ROUTINE fn,
                                        LPVOID param, DWORD flags, LPDWORD id) {
    th_log("CreateThread", (void *)fn, _ReturnAddress());
    return g_ct_orig ? g_ct_orig(sa, stack, fn, param, flags, id) : NULL;
}

static LONG NTAPI hook_nt_create_thread_ex(PHANDLE h, ACCESS_MASK acc, PVOID oa, HANDLE proc, PVOID start,
                                           PVOID param, ULONG flags, SIZE_T zero, SIZE_T stack,
                                           SIZE_T maxstack, PVOID list) {
    th_log("NtCreateThreadEx", start, _ReturnAddress());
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

void maybe_hook_threads(void) {
    HMODULE k32, ntdll, exe;
    IMAGE_DOS_HEADER *dos;
    IMAGE_NT_HEADERS *nt;
    UINT_PTR n = 0, nt_slots = 0;
    if (g_n) return;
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
    k32 = GetModuleHandleA("kernel32.dll");
    ntdll = GetModuleHandleA("ntdll.dll");
    g_ct_orig = k32 ? (CreateThreadFn)GetProcAddress(k32, "CreateThread") : NULL;
    g_ntcte_orig = ntdll ? (NtCreateThreadExFn)GetProcAddress(ntdll, "NtCreateThreadEx") : NULL;
    th_patch((UINT_PTR)g_ct_orig, (void *)hook_create_thread, &n);
    th_patch((UINT_PTR)g_ntcte_orig, (void *)hook_nt_create_thread_ex, &nt_slots);
    say("thread log: CreateThread %lu slots, NtCreateThreadEx %lu slots, game %p..%p",
        (unsigned long)n, (unsigned long)nt_slots, (void *)g_game_lo, (void *)g_game_hi);
}

void thread_unhook(void) {
    DWORD old;
    int i;
    for (i = g_n - 1; i >= 0; i--) {
        if (g_slots[i] && VirtualProtect(g_slots[i], 4, PAGE_READWRITE, &old)) {
            InterlockedExchangePointer((void *volatile *)g_slots[i], (void *)g_slot_orig[i]);
            VirtualProtect(g_slots[i], 4, old, &old);
        }
    }
    g_n = 0;
}
#else
void maybe_hook_threads(void) {}
void thread_unhook(void) {}
#endif
