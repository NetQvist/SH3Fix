// window.c - the game window and the Windows APIs around it:
//  - ChangeDisplaySettingsA becomes a no-op (the game and Bink switch the desktop mode with it);
//  - the game window (class "3D-Engine") becomes a borderless popup covering the primary monitor;
//  - cursor clipping to the picture;
//  - mouse: sh3.exe reads GetCursorPos+ScreenToClient and expects client == backbuffer pixels, so ScreenToClient,
//    ClientToScreen and GetClientRect are remapped for calls coming from sh3.exe (d3d9 must see the real window);
//  - low-level input hooks installed from the main thread are moved to a message-pumping helper thread.
// See docs/display.md and docs/sh3fix.md.
#include "sh3fix.h"

HWND g_hwnd;
RECT g_mon;
UINT_PTR g_exeLo, g_exeHi;
int g_active;
static WNDPROC g_origWndProc;

int from_exe(void *ra) { return (UINT_PTR)ra >= g_exeLo && (UINT_PTR)ra < g_exeHi; }

/* Destination rectangle of the backbuffer inside the client area (client coords). */
int dest_rect(RECT *d) {
    RECT c;
    LONG bw = g_bbW, bh = g_bbH;
    if (!g_hwnd || bw <= 0 || bh <= 0) return 0;
    GetClientRect(g_hwnd, &c);              /* not from sh3.exe -> real rect */
    LONG cw = c.right, ch = c.bottom;
    if (cw <= 0 || ch <= 0) return 0;
    if (!cfg.pillarbox) { *d = c; return 1; }
    LONG w = cw, h = ch;
    if ((LONGLONG)cw * bh > (LONGLONG)ch * bw) w = (LONG)((LONGLONG)ch * bw / bh);   /* bars left/right */
    else h = (LONG)((LONGLONG)cw * bh / bw);                                     /* bars top/bottom */
    d->left = (cw - w) / 2; d->top = (ch - h) / 2; d->right = d->left + w; d->bottom = d->top + h;
    return 1;
}

/* Cursor clip ([Display] ClipCursor). It follows the real foreground window, not g_active: g_active is sampled at
   window creation and then only updated by WM_ACTIVATEAPP, which may never come when the window gets focus during
   loading, and doesn't come at all for switches to and from the game's own popups (same thread). The clip is held
   only while the game window itself is in front and not minimized; a popup of the game's in front releases it,
   like the input read (focus.c).
   Edge-triggered: ClipCursor is called when the state or the wanted rect changes, or when forced by a window event
   (activation, size, move, device reset), never every frame. A clip that another program set while the game is
   in the background is never touched (ClipCursor(NULL) only releases a clip that SH3Fix set). */
static int g_clipOn;                  /* SH3Fix holds a clip */
static RECT g_clipRect;               /* ...this one */
/* seams for the unit tests */
static HWND (WINAPI *g_clipFg)(void) = GetForegroundWindow;
static BOOL (WINAPI *g_clipSet)(const RECT *) = ClipCursor;

/* The screen rect to clip to: the whole window with widescreen (the 3D view spans it), else the picture. */
static int clip_rect(RECT *r) {
    RECT d;
    if (g_realW > 0 && cfg.widescreen) return GetWindowRect(g_hwnd, r) && r->right > r->left && r->bottom > r->top;
    if (!dest_rect(&d)) return 0;
    POINT a = {d.left, d.top}, b = {d.right, d.bottom};
    ClientToScreen(g_hwnd, &a); ClientToScreen(g_hwnd, &b);   /* our hook only remaps calls from sh3.exe */
    SetRect(r, a.x, a.y, b.x, b.y);
    return 1;
}

/* front: 1 / 0 as told by WM_ACTIVATEAPP, -1 = ask Windows. force: call ClipCursor even if nothing changed. */
static void clip_update(int front, int force) {
    RECT want;
    if (!cfg.clip_cursor || !g_hwnd) return;
    if (front < 0) front = g_clipFg() == g_hwnd;
    if (front && !IsIconic(g_hwnd) && clip_rect(&want)) {
        if (g_clipOn && !force && EqualRect(&want, &g_clipRect)) return;
        if (!g_clipOn) slog("ClipCursor: on (%ld,%ld %ldx%ld)", want.left, want.top, want.right - want.left, want.bottom - want.top);
        g_clipSet(&want);
        g_clipRect = want; g_clipOn = 1;
    } else if (g_clipOn) {
        slog("ClipCursor: off (game window not in front)");
        g_clipSet(NULL);
        g_clipOn = 0;
    }
}

/* After a window or device change: reapply the clip (or release it) for the current foreground window. */
void apply_clip(void) { clip_update(-1, 1); }
/* Once per presented frame: catches focus changes that came without WM_ACTIVATEAPP, and rect changes. */
void poll_clip(void) { clip_update(-1, 0); }

static LONG (WINAPI *o_ChangeDisplaySettingsA)(DEVMODEA *, DWORD);
static LONG WINAPI h_ChangeDisplaySettingsA(DEVMODEA *dm, DWORD flags) {
    if (dm) slog("blocked ChangeDisplaySettingsA(%lux%lu %luHz, flags=0x%lx) from %p",
                 dm->dmPelsWidth, dm->dmPelsHeight, dm->dmDisplayFrequency, flags, __builtin_return_address(0));
    else slog("blocked ChangeDisplaySettingsA(NULL, flags=0x%lx) from %p", flags, __builtin_return_address(0));
    return DISP_CHANGE_SUCCESSFUL;
}

static LRESULT CALLBACK fix_wndproc(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
    case WM_ERASEBKGND: {
        RECT c; GetClientRect(h, &c);
        FillRect((HDC)w, &c, (HBRUSH)GetStockObject(BLACK_BRUSH));
        return 1;
    }
    case WM_CLOSE: case WM_DESTROY: case WM_ENDSESSION:
        slog("exit trace: game window got %s%s on thread %lu%s", m == WM_CLOSE ? "WM_CLOSE" : m == WM_DESTROY ? "WM_DESTROY" : "WM_ENDSESSION",
             InSendMessage() ? " (sent from another thread)" : "", GetCurrentThreadId(), thread_tag());
        log_callers();
        break;
    case WM_SYSCOMMAND:
        if ((w & 0xfff0) == SC_CLOSE) slog("exit trace: game window got SC_CLOSE (Alt+F4 or the window menu)");
        break;
    case WM_ACTIVATEAPP:
        g_active = (int)w;
        slog("WM_ACTIVATEAPP %d%s", (int)w, !w && cfg.always_active ? " (not passed to the game: AlwaysActive)" : "");
        clip_update(w ? 1 : 0, 1);   /* trust the message now; poll_clip corrects it at the next frame if needed */
        /* AlwaysActive: the game never hears that it lost focus, so its active flag (sh3.exe!0x00543c1a) stays 1:
           no Sleep(15) per frame, no skipped presents. Its input read is gated on real focus instead (focus.c). */
        if (!w && cfg.always_active) return 0;
        break;
    case WM_SIZE: case WM_MOVE:
        apply_clip();
        break;
    case WM_KEYDOWN: case WM_SYSKEYDOWN:
        /* [Screenshot]: shots are on Print Screen (screenshot.c). CTRL+F11 is swallowed, auto-repeats too, so the game
           never saves its own (wrong-size) BMP; its other caller of Screenshot_SaveBMP (sequence capture) is left
           alone. With Enabled=0 the key goes to the game. */
        if (w == VK_F11 && shot_enabled() && (GetKeyState(VK_CONTROL) & 0x8000)) return 0;
        break;
    }
    return CallWindowProcA(g_origWndProc, h, m, w, l);
}

static HWND (WINAPI *o_CreateWindowExA)(DWORD, LPCSTR, LPCSTR, DWORD, int, int, int, int, HWND, HMENU, HINSTANCE, LPVOID);
static HWND WINAPI h_CreateWindowExA(DWORD ex, LPCSTR cls, LPCSTR title, DWORD style, int x, int y, int w, int h,
                                     HWND parent, HMENU menu, HINSTANCE inst, LPVOID param) {
    int isGame = HIWORD((ULONG_PTR)cls) && lstrcmpiA(cls, "3D-Engine") == 0 && !g_hwnd;
    if (isGame) install_game_code_hooks();   /* main.c: sh3.exe and Kernel.dll hooks, after every .act has loaded */
    if (isGame && cfg.borderless) {
        slog("game window requested: style=0x%lx %d,%d %dx%d -> borderless %ld,%ld %ldx%ld", style, x, y, w, h,
             g_mon.left, g_mon.top, g_mon.right - g_mon.left, g_mon.bottom - g_mon.top);
        style = WS_POPUP | WS_VISIBLE;
        ex = WS_EX_APPWINDOW;
        x = g_mon.left; y = g_mon.top; w = g_mon.right - g_mon.left; h = g_mon.bottom - g_mon.top;
    }
    HWND r = o_CreateWindowExA(ex, cls, title, style, x, y, w, h, parent, menu, inst, param);
    if (isGame && r) {
        g_hwnd = r;
        SetClassLongPtrA(r, GCLP_HBRBACKGROUND, (LONG_PTR)GetStockObject(BLACK_BRUSH));
        g_origWndProc = (WNDPROC)SetWindowLongPtrA(r, GWLP_WNDPROC, (LONG_PTR)fix_wndproc);
        g_active = GetForegroundWindow() == r;
        slog("game window %p created", (void *)r);
        if (cfg.background_audio) hook_dsound();
        shot_key_start();
    }
    return r;
}

/* Low-level input hooks (WH_KEYBOARD_LL / WH_MOUSE_LL) are called on the thread that installed them, through
   its message queue. If that is the game's main thread, every key/mouse event in the whole system waits for it,
   and it doesn't pump messages while loading, so all other programs stall. Install such hooks from a helper
   thread that does nothing but pump messages.
   A caller inside some DllMain holds the loader lock; a new thread can't start until it is released, so creating
   the pump thread there and waiting for it would hang the process. In that case, if the pump thread doesn't exist
   yet, the hook is installed directly on the calling thread (unrelayed).
   Nothing here may hang the caller: the pump thread is started once under an SRW lock, every wait has a timeout,
   and on any failure (thread not created or not ready, post failed, request not taken in time) the hook is
   installed directly instead. A failed start is not retried. Both SetWindowsHookExA and ...W are relayed. */
#define PEB_LOADER_LOCK 0xa0   /* PEB (x86) -> RTL_CRITICAL_SECTION *LoaderLock */
static int loader_lock_held(void) {
    BYTE *peb = (BYTE *)__readfsdword(0x30);
    RTL_CRITICAL_SECTION *ll = *(RTL_CRITICAL_SECTION **)(peb + PEB_LOADER_LOCK);
    return ll && (DWORD)(ULONG_PTR)ll->OwningThread == GetCurrentThreadId();
}
/* A request lives on the heap with two references (caller + pump thread); the last one frees it, so a caller that
   gave up waiting never leaves the pump thread with a dangling pointer. state: 0 pending, 1 taken by the pump
   thread, 2 abandoned by the caller (the pump thread then skips it). */
typedef struct { int id, wide; HOOKPROC proc; HINSTANCE mod; HHOOK result; HANDLE done; volatile LONG state, refs; } LLReq;
static volatile DWORD g_llTid;        /* pump thread id, set only once it is ready */
static volatile LONG g_llFailed;      /* the pump thread could not be started: install directly from now on */
static SRWLOCK g_llLock = SRWLOCK_INIT;
static DWORD g_llTimeoutMs = 5000;
#define WM_SH3FIX_HOOK (WM_APP + 0x31)
static HHOOK (WINAPI *o_SetWindowsHookExA)(int, HOOKPROC, HINSTANCE, DWORD);
static HHOOK (WINAPI *o_SetWindowsHookExW)(int, HOOKPROC, HINSTANCE, DWORD);
/* seams for the unit tests' failure paths */
static HANDLE (WINAPI *g_llCreateThread)(LPSECURITY_ATTRIBUTES, SIZE_T, LPTHREAD_START_ROUTINE, LPVOID, DWORD, LPDWORD) = CreateThread;
static BOOL (WINAPI *g_llPost)(DWORD, UINT, WPARAM, LPARAM) = PostThreadMessageA;

static void ll_release(LLReq *r) {
    if (InterlockedDecrement(&r->refs) == 0) { CloseHandle(r->done); HeapFree(GetProcessHeap(), 0, r); }
}

static DWORD WINAPI ll_thread(LPVOID ready) {
    MSG m;
    PeekMessageA(&m, NULL, 0, 0, PM_NOREMOVE);   /* create the message queue */
    SetEvent((HANDLE)ready);
    while (GetMessageA(&m, NULL, 0, 0) > 0) {
        if (!m.hwnd && m.message == WM_SH3FIX_HOOK) {
            LLReq *r = (LLReq *)m.lParam;
            if (InterlockedCompareExchange(&r->state, 1, 0) == 0) {
                r->result = (r->wide ? o_SetWindowsHookExW : o_SetWindowsHookExA)(r->id, r->proc, r->mod, 0);
                SetEvent(r->done);
            }
            ll_release(r);
            continue;
        }
        DispatchMessageA(&m);
    }
    return 0;
}

/* Starts the pump thread once; returns its id, or 0 if it isn't available (caller installs directly). */
static DWORD ll_start(void) {
    if (g_llTid || g_llFailed) return g_llTid;
    AcquireSRWLockExclusive(&g_llLock);
    if (!g_llTid && !g_llFailed) {
        HANDLE ready = CreateEventA(NULL, TRUE, FALSE, NULL);
        DWORD tid = 0;
        HANDLE th = ready ? g_llCreateThread(NULL, 0, ll_thread, ready, 0, &tid) : NULL;
        if (th && WaitForSingleObject(ready, g_llTimeoutMs) == WAIT_OBJECT_0) g_llTid = tid;
        else {
            g_llFailed = 1;   /* a thread that starts late just pumps an empty queue; ready is leaked for it */
            slog("low-level hook relay: pump thread %s, installing hooks directly", th ? "not ready in time" : "not created");
            if (th) ready = NULL;
        }
        if (th) CloseHandle(th);
        if (ready) CloseHandle(ready);
    }
    ReleaseSRWLockExclusive(&g_llLock);
    return g_llTid;
}

/* Hands the hook to the pump thread. Returns 1 and sets *out if it was installed there, 0 if the caller must
   install it directly (nothing was installed). */
static int ll_relay(int id, int wide, HOOKPROC proc, HINSTANCE mod, HHOOK *out) {
    DWORD tid = ll_start();
    if (!tid) return 0;
    LLReq *r = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof *r);
    if (!r) return 0;
    r->id = id; r->wide = wide; r->proc = proc; r->mod = mod; r->refs = 2;
    r->done = CreateEventA(NULL, TRUE, FALSE, NULL);
    if (!r->done || !g_llPost(tid, WM_SH3FIX_HOOK, 0, (LPARAM)r)) {
        slog("low-level hook relay: post to pump thread %lu failed", tid);
        if (r->done) CloseHandle(r->done);
        HeapFree(GetProcessHeap(), 0, r);
        return 0;
    }
    if (WaitForSingleObject(r->done, g_llTimeoutMs) != WAIT_OBJECT_0) {
        if (InterlockedCompareExchange(&r->state, 2, 0) == 0) {   /* not taken: abandon it */
            slog("low-level hook relay: pump thread %lu did not take the request in time", tid);
            ll_release(r);
            return 0;
        }
        WaitForSingleObject(r->done, INFINITE);   /* taken: the pump thread is inside SetWindowsHookEx right now */
    }
    *out = r->result;
    ll_release(r);
    return 1;
}

static HHOOK ll_install(int wide, int id, HOOKPROC proc, HINSTANCE mod, DWORD tid, void *ra) {
    char name[MAX_PATH] = "?";
    char fn = wide ? 'W' : 'A';
    HMODULE caller;
    HHOOK (WINAPI *orig)(int, HOOKPROC, HINSTANCE, DWORD) = wide ? o_SetWindowsHookExW : o_SetWindowsHookExA;
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)ra, &caller))
        GetModuleFileNameA(caller, name, MAX_PATH);
    if ((id == WH_KEYBOARD_LL || id == WH_MOUSE_LL) && cfg.relay_ll_hooks && GetCurrentThreadId() != g_llTid) {
        HHOOK h;
        if (!g_llTid && loader_lock_held()) {
            h = orig(id, proc, mod, tid);
            slog("SetWindowsHookEx%c(id=%d, tid=%lu) from %s under loader lock -> not relayed (no pump thread yet), thread %lu, hook=%p",
                 fn, id, tid, name, GetCurrentThreadId(), (void *)h);
            return h;
        }
        if (ll_relay(id, wide, proc, mod, &h)) {
            slog("SetWindowsHookEx%c(id=%d, tid=%lu) from %s -> relayed to pump thread %lu, hook=%p", fn, id, tid, name, g_llTid, (void *)h);
            return h;
        }
        h = orig(id, proc, mod, tid);
        slog("SetWindowsHookEx%c(id=%d, tid=%lu) from %s -> relay failed, installed directly on thread %lu, hook=%p",
             fn, id, tid, name, GetCurrentThreadId(), (void *)h);
        return h;
    }
    HHOOK h = orig(id, proc, mod, tid);
    slog("SetWindowsHookEx%c(id=%d, tid=%lu) from %s (thread %lu) -> %p", fn, id, tid, name, GetCurrentThreadId(), (void *)h);
    return h;
}
/* For SH3Fix's own low-level hook on a thread that pumps its own messages (screenshot.c): installed right there,
   not relayed and not logged as a caller's. */
HHOOK set_ll_hook_direct(int id, HOOKPROC proc, HINSTANCE mod) {
    return (o_SetWindowsHookExW ? o_SetWindowsHookExW : SetWindowsHookExW)(id, proc, mod, 0);
}

static HHOOK WINAPI h_SetWindowsHookExA(int id, HOOKPROC proc, HINSTANCE mod, DWORD tid) {
    return ll_install(0, id, proc, mod, tid, __builtin_return_address(0));
}
static HHOOK WINAPI h_SetWindowsHookExW(int id, HOOKPROC proc, HINSTANCE mod, DWORD tid) {
    return ll_install(1, id, proc, mod, tid, __builtin_return_address(0));
}

/* Coordinate remap for sh3.exe: its "client" space is the backbuffer. */
static BOOL (WINAPI *o_ScreenToClient)(HWND, LPPOINT);
static BOOL WINAPI h_ScreenToClient(HWND h, LPPOINT p) {
    BOOL r = o_ScreenToClient(h, p);
    RECT d;
    if (r && h == g_hwnd && p && from_exe(__builtin_return_address(0)) && dest_rect(&d)) {
        p->x = (LONG)((LONGLONG)(p->x - d.left) * g_bbW / (d.right - d.left));
        p->y = (LONG)((LONGLONG)(p->y - d.top) * g_bbH / (d.bottom - d.top));
    }
    return r;
}

static BOOL (WINAPI *o_ClientToScreen)(HWND, LPPOINT);
static BOOL WINAPI h_ClientToScreen(HWND h, LPPOINT p) {
    RECT d;
    if (h == g_hwnd && p && from_exe(__builtin_return_address(0)) && dest_rect(&d)) {
        p->x = d.left + (LONG)((LONGLONG)p->x * (d.right - d.left) / g_bbW);
        p->y = d.top + (LONG)((LONGLONG)p->y * (d.bottom - d.top) / g_bbH);
    }
    return o_ClientToScreen(h, p);
}

static BOOL (WINAPI *o_GetClientRect)(HWND, LPRECT);
static BOOL WINAPI h_GetClientRect(HWND h, LPRECT r) {
    BOOL ok = o_GetClientRect(h, r);
    if (ok && h == g_hwnd && r && g_bbW > 0 && from_exe(__builtin_return_address(0))) {
        r->left = 0; r->top = 0; r->right = g_bbW; r->bottom = g_bbH;
    }
    return ok;
}

/* Mouselook (sh3.exe!0x004011d0) takes the window's screen rect, intersects it with 0,0..SM_CXSCREEN,SM_CYSCREEN
   (the primary monitor) and re-centres the cursor there every frame. On another monitor ([Display] Monitor) the
   intersection is empty or cut, the centre lands on the primary monitor and the cursor clip pulls it back: a huge
   delta every frame and the camera spins. For sh3.exe's calls, "the screen" is the game monitor. */
static BOOL (WINAPI *o_IntersectRect)(LPRECT, const RECT *, const RECT *);
static BOOL WINAPI h_IntersectRect(LPRECT d, const RECT *a, const RECT *b) {
    if (a && b && from_exe(__builtin_return_address(0)) && g_mon.right > g_mon.left && b->left == 0 && b->top == 0 &&
        b->right == GetSystemMetrics(SM_CXSCREEN) && b->bottom == GetSystemMetrics(SM_CYSCREEN)) {
        RECT m = g_mon;                                /* a copy: d may alias b */
        return o_IntersectRect(d, a, &m);
    }
    return o_IntersectRect(d, a, b);
}

void install_window_hooks(void) {
    MH_CreateHookApi(L"user32", "IntersectRect", (void *)h_IntersectRect, (void **)&o_IntersectRect);
    if (cfg.block_mode_changes)
        MH_CreateHookApi(L"user32", "ChangeDisplaySettingsA", (void *)h_ChangeDisplaySettingsA, (void **)&o_ChangeDisplaySettingsA);
    MH_CreateHookApi(L"user32", "CreateWindowExA", (void *)h_CreateWindowExA, (void **)&o_CreateWindowExA);
    MH_CreateHookApi(L"user32", "ScreenToClient", (void *)h_ScreenToClient, (void **)&o_ScreenToClient);
    MH_CreateHookApi(L"user32", "ClientToScreen", (void *)h_ClientToScreen, (void **)&o_ClientToScreen);
    MH_CreateHookApi(L"user32", "GetClientRect", (void *)h_GetClientRect, (void **)&o_GetClientRect);
    MH_CreateHookApi(L"user32", "SetWindowsHookExA", (void *)h_SetWindowsHookExA, (void **)&o_SetWindowsHookExA);
    MH_CreateHookApi(L"user32", "SetWindowsHookExW", (void *)h_SetWindowsHookExW, (void **)&o_SetWindowsHookExW);
}
