// trace.c - exit trace: who ends the game. Logging only; every call goes on unchanged.
// The game leaves its main loop only when its message pump takes WM_QUIT (sh3.exe Frame_PumpAndUpdate, 0x401c10),
// and a process can also end through ExitProcess or TerminateProcess from any module. A tester's log once showed a
// clean exit 130 ms after the first frame with nothing to say why, so these are logged with the thread and the
// modules on its stack:
// - ExitProcess / RtlExitUserProcess (the first one only), TerminateProcess on this process.
// - PostQuitMessage; PostThreadMessage(WM_QUIT); PostMessage/SendMessage of WM_QUIT, or of WM_CLOSE, WM_DESTROY or
//   SC_CLOSE to the game window; DestroyWindow of the game window.
// - A thread taking WM_QUIT from its queue (PeekMessage/GetMessage, first few only).
// - window.c logs WM_CLOSE, WM_DESTROY, SC_CLOSE and WM_ENDSESSION as the game window receives them.
#include "sh3fix.h"

DWORD g_mainTid;   /* the thread that loaded SH3Fix (sh3.exe's main thread): main.c install */

static HMODULE g_self;

const char *thread_tag(void) {
    return GetCurrentThreadId() == g_mainTid ? " (game thread)" : "";
}

/* The return addresses on this thread's stack (a word in code, just after a call instruction), outside SH3Fix:
   the modules that led here, nearest first. */
void log_callers(void) {
    NT_TIB *tib = (NT_TIB *)NtCurrentTeb();
    UINT_PTR *sp = (UINT_PTR *)__builtin_frame_address(0), *top = (UINT_PTR *)tib->StackBase;
    int found = 0;
    for (int i = 0; sp + i < top && i < 2048 && found < 8; i++) {
        UINT_PTR v = sp[i];
        MEMORY_BASIC_INFORMATION mi;
        if (v < 0x10000 || !VirtualQuery((void *)v, &mi, sizeof mi) || mi.State != MEM_COMMIT ||
            !(mi.Protect & (PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY)))
            continue;
        if (mi.AllocationBase == (void *)g_self) continue;
        const BYTE *q = (const BYTE *)v;
        if (v - 6 < (UINT_PTR)mi.BaseAddress) continue;
        if (!(q[-5] == 0xe8 || q[-6] == 0xff || q[-2] == 0xff || q[-3] == 0xff)) continue;
        char s[MAX_PATH + 32];
        mod_of(v, s, sizeof s);
        slog("    stack: %s", s);
        found++;
    }
}

static void who_called(void *ra, char *out, int n) { mod_of((UINT_PTR)ra, out, n); }

static volatile LONG g_exitLogged;
static void log_exit(const char *what, UINT code, void *ra) {
    if (InterlockedExchange(&g_exitLogged, 1)) return;
    char c[MAX_PATH + 32];
    who_called(ra, c, sizeof c);
    slog("exit trace: %s(%u) on thread %lu%s, called from %s", what, code, GetCurrentThreadId(), thread_tag(), c);
    log_callers();
}

static VOID (WINAPI *o_ExitProcess)(UINT);
static VOID WINAPI h_ExitProcess(UINT code) {
    log_exit("ExitProcess", code, __builtin_return_address(0));
    o_ExitProcess(code);
}
static VOID (NTAPI *o_RtlExitUserProcess)(UINT);
static VOID NTAPI h_RtlExitUserProcess(UINT code) {
    log_exit("RtlExitUserProcess", code, __builtin_return_address(0));
    o_RtlExitUserProcess(code);
}
static BOOL (WINAPI *o_TerminateProcess)(HANDLE, UINT);
static BOOL WINAPI h_TerminateProcess(HANDLE h, UINT code) {
    if (h == GetCurrentProcess() || GetProcessId(h) == GetCurrentProcessId()) {
        char c[MAX_PATH + 32];
        who_called(__builtin_return_address(0), c, sizeof c);
        slog("exit trace: TerminateProcess(this process, %u) on thread %lu%s, called from %s", code, GetCurrentThreadId(), thread_tag(), c);
        log_callers();
    }
    return o_TerminateProcess(h, code);
}

static VOID (WINAPI *o_PostQuitMessage)(int);
static VOID WINAPI h_PostQuitMessage(int code) {
    char c[MAX_PATH + 32];
    who_called(__builtin_return_address(0), c, sizeof c);
    slog("exit trace: PostQuitMessage(%d) on thread %lu%s, called from %s", code, GetCurrentThreadId(), thread_tag(), c);
    log_callers();
    o_PostQuitMessage(code);
}

/* WM_QUIT anywhere, or a close of the game window. */
static int closes_game(HWND h, UINT m, WPARAM w) {
    if (m == WM_QUIT) return 1;
    if (!g_hwnd || h != g_hwnd) return 0;
    return m == WM_CLOSE || m == WM_DESTROY || (m == WM_SYSCOMMAND && (w & 0xfff0) == SC_CLOSE);
}
static const char *msg_name(UINT m) {
    return m == WM_QUIT ? "WM_QUIT" : m == WM_CLOSE ? "WM_CLOSE" : m == WM_DESTROY ? "WM_DESTROY" : m == WM_SYSCOMMAND ? "SC_CLOSE" : "?";
}
static void log_msg(const char *fn, HWND h, UINT m, WPARAM w, void *ra) {
    char c[MAX_PATH + 32];
    who_called(ra, c, sizeof c);
    slog("exit trace: %s(%p, %s, 0x%lx) on thread %lu%s, called from %s", fn, (void *)h, msg_name(m), (unsigned long)w,
         GetCurrentThreadId(), thread_tag(), c);
    log_callers();
}

static BOOL (WINAPI *o_PostThreadMessageA)(DWORD, UINT, WPARAM, LPARAM);
static BOOL WINAPI h_PostThreadMessageA(DWORD t, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_QUIT) {
        char c[MAX_PATH + 32];
        who_called(__builtin_return_address(0), c, sizeof c);
        slog("exit trace: PostThreadMessageA(thread %lu%s, WM_QUIT, %ld) on thread %lu%s, called from %s", t,
             t == g_mainTid ? " (game thread)" : "", (long)w, GetCurrentThreadId(), thread_tag(), c);
        log_callers();
    }
    return o_PostThreadMessageA(t, m, w, l);
}
static BOOL (WINAPI *o_PostThreadMessageW)(DWORD, UINT, WPARAM, LPARAM);
static BOOL WINAPI h_PostThreadMessageW(DWORD t, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_QUIT) {
        char c[MAX_PATH + 32];
        who_called(__builtin_return_address(0), c, sizeof c);
        slog("exit trace: PostThreadMessageW(thread %lu%s, WM_QUIT, %ld) on thread %lu%s, called from %s", t,
             t == g_mainTid ? " (game thread)" : "", (long)w, GetCurrentThreadId(), thread_tag(), c);
        log_callers();
    }
    return o_PostThreadMessageW(t, m, w, l);
}

#define MSG_HOOK(name, ret, call)                                                                \
    static ret (WINAPI *o_##name)(HWND, UINT, WPARAM, LPARAM);                                   \
    static ret WINAPI h_##name(HWND h, UINT m, WPARAM w, LPARAM l) {                             \
        if (closes_game(h, m, w)) log_msg(#name, h, m, w, __builtin_return_address(0));          \
        return call;                                                                             \
    }
MSG_HOOK(PostMessageA, BOOL, o_PostMessageA(h, m, w, l))
MSG_HOOK(PostMessageW, BOOL, o_PostMessageW(h, m, w, l))
MSG_HOOK(SendMessageA, LRESULT, o_SendMessageA(h, m, w, l))
MSG_HOOK(SendMessageW, LRESULT, o_SendMessageW(h, m, w, l))

static BOOL (WINAPI *o_DestroyWindow)(HWND);
static BOOL WINAPI h_DestroyWindow(HWND h) {
    if (g_hwnd && h == g_hwnd) {
        char c[MAX_PATH + 32];
        who_called(__builtin_return_address(0), c, sizeof c);
        slog("exit trace: DestroyWindow(game window) on thread %lu%s, called from %s", GetCurrentThreadId(), thread_tag(), c);
        log_callers();
    }
    return o_DestroyWindow(h);
}

/* A thread takes WM_QUIT from its queue: the game's pump ends its main loop on it. */
static volatile LONG g_quitSeen;
static void quit_taken(const char *fn, const MSG *msg, void *ra) {
    if (InterlockedIncrement(&g_quitSeen) > 4) return;
    char c[MAX_PATH + 32];
    who_called(ra, c, sizeof c);
    slog("exit trace: WM_QUIT (%ld) taken by %s on thread %lu%s, called from %s", (long)msg->wParam, fn,
         GetCurrentThreadId(), thread_tag(), c);
}
static BOOL (WINAPI *o_PeekMessageA)(MSG *, HWND, UINT, UINT, UINT);
static BOOL WINAPI h_PeekMessageA(MSG *msg, HWND h, UINT lo, UINT hi, UINT rm) {
    BOOL r = o_PeekMessageA(msg, h, lo, hi, rm);
    if (r && msg && msg->message == WM_QUIT) quit_taken("PeekMessageA", msg, __builtin_return_address(0));
    return r;
}
static BOOL (WINAPI *o_PeekMessageW)(MSG *, HWND, UINT, UINT, UINT);
static BOOL WINAPI h_PeekMessageW(MSG *msg, HWND h, UINT lo, UINT hi, UINT rm) {
    BOOL r = o_PeekMessageW(msg, h, lo, hi, rm);
    if (r && msg && msg->message == WM_QUIT) quit_taken("PeekMessageW", msg, __builtin_return_address(0));
    return r;
}
static BOOL (WINAPI *o_GetMessageA)(MSG *, HWND, UINT, UINT);
static BOOL WINAPI h_GetMessageA(MSG *msg, HWND h, UINT lo, UINT hi) {
    BOOL r = o_GetMessageA(msg, h, lo, hi);
    if (r == 0 && msg) quit_taken("GetMessageA", msg, __builtin_return_address(0));
    return r;
}
static BOOL (WINAPI *o_GetMessageW)(MSG *, HWND, UINT, UINT);
static BOOL WINAPI h_GetMessageW(MSG *msg, HWND h, UINT lo, UINT hi) {
    BOOL r = o_GetMessageW(msg, h, lo, hi);
    if (r == 0 && msg) quit_taken("GetMessageW", msg, __builtin_return_address(0));
    return r;
}

/* main.c install, before the hooks are enabled. */
void install_exit_trace(void) {
    GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       (LPCSTR)(void *)install_exit_trace, &g_self);
    struct { const wchar_t *dll; const char *fn; void *h; void **o; } t[] = {
        {L"kernel32", "ExitProcess", (void *)h_ExitProcess, (void **)&o_ExitProcess},
        {L"ntdll", "RtlExitUserProcess", (void *)h_RtlExitUserProcess, (void **)&o_RtlExitUserProcess},
        {L"kernel32", "TerminateProcess", (void *)h_TerminateProcess, (void **)&o_TerminateProcess},
        {L"user32", "PostQuitMessage", (void *)h_PostQuitMessage, (void **)&o_PostQuitMessage},
        {L"user32", "PostThreadMessageA", (void *)h_PostThreadMessageA, (void **)&o_PostThreadMessageA},
        {L"user32", "PostThreadMessageW", (void *)h_PostThreadMessageW, (void **)&o_PostThreadMessageW},
        {L"user32", "PostMessageA", (void *)h_PostMessageA, (void **)&o_PostMessageA},
        {L"user32", "PostMessageW", (void *)h_PostMessageW, (void **)&o_PostMessageW},
        {L"user32", "SendMessageA", (void *)h_SendMessageA, (void **)&o_SendMessageA},
        {L"user32", "SendMessageW", (void *)h_SendMessageW, (void **)&o_SendMessageW},
        {L"user32", "DestroyWindow", (void *)h_DestroyWindow, (void **)&o_DestroyWindow},
        {L"user32", "PeekMessageA", (void *)h_PeekMessageA, (void **)&o_PeekMessageA},
        {L"user32", "PeekMessageW", (void *)h_PeekMessageW, (void **)&o_PeekMessageW},
        {L"user32", "GetMessageA", (void *)h_GetMessageA, (void **)&o_GetMessageA},
        {L"user32", "GetMessageW", (void *)h_GetMessageW, (void **)&o_GetMessageW},
    };
    int ok = 0, n = (int)(sizeof t / sizeof t[0]);
    for (int i = 0; i < n; i++) {
        MH_STATUS s = MH_CreateHookApi(t[i].dll, t[i].fn, t[i].h, t[i].o);
        if (s == MH_OK) ok++;
        else slog("exit trace: %s hook %s", t[i].fn, MH_StatusToString(s));
    }
    slog("exit trace: %d/%d hooks (game thread %lu)", ok, n, g_mainTid);
}
