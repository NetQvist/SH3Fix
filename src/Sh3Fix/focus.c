// focus.c - keep the game running as if focused: AlwaysActive (input read gated on real focus; the window side is in
// window.c's WM_ACTIVATEAPP handling), BackgroundAudio, NoPowerThrottling. See docs/sh3fix.md.
#include "sh3fix.h"

/* sh3.exe!SH3_READ_INPUT: per-frame keyboard/mouse read (GetAsyncKeyState, GetCursorPos, mouselook SetCursorPos),
   thiscall with one stack argument (ret 4), return value unused by its only caller 0x00401d9e. The game calls it
   only while its active flag is set; with AlwaysActive that flag stays set, so skip it while the window really
   isn't in front (those APIs read and move the global keyboard/mouse). Ask Windows every frame rather than trust
   g_active: that is sampled once at window creation and then only updated by WM_ACTIVATEAPP, so if the window
   comes up without focus (the taskbar keeps it while the game loads) and later gets it without that message,
   input stays dead until the next switch out and back. */
static void (__thiscall *o_ReadInput)(void *, DWORD);
static void __fastcall h_ReadInput(void *self, void *edx, DWORD arg) {
    static int last = -1;
    int front = GetForegroundWindow() == g_hwnd;
    (void)edx;
    if (front != last) {
        slog("AlwaysActive: input read %s (game window %sin front, WM_ACTIVATEAPP state %d)",
             front ? "on" : "off", front ? "" : "not ", g_active);
        last = front;
    }
    if (!front) return;
    o_ReadInput(self, arg);
}

/* BackgroundAudio: DirectSound mutes secondary buffers without DSBCAPS_GLOBALFOCUS while its cooperative window
   isn't in front. sound.act creates the device with DirectSoundCreate8 (dsound.dll ordinal 11); hook it, then hook
   IDirectSound8::CreateSoundBuffer (vtable index 3, method code shared by all objects) and add the flag. */
#define SF_DSBCAPS_PRIMARYBUFFER 0x00000001
#define SF_DSBCAPS_STICKYFOCUS   0x00004000
#define SF_DSBCAPS_GLOBALFOCUS   0x00008000
typedef struct { DWORD dwSize, dwFlags, dwBufferBytes, dwReserved; void *lpwfxFormat; GUID guid3DAlgorithm; } SF_DSBUFFERDESC;  /* 36 bytes (20 in DirectX 7) */
static HRESULT (WINAPI *o_CreateSoundBuffer)(void *, SF_DSBUFFERDESC *, void **, void *);
static HRESULT (WINAPI *o_DirectSoundCreate8)(const GUID *, void **, void *);
static LONG g_dsBuffers;

static HRESULT WINAPI h_CreateSoundBuffer(void *ds, SF_DSBUFFERDESC *d, void **out, void *outer) {
    SF_DSBUFFERDESC copy;
    if (d && d->dwSize >= 8 && !(d->dwFlags & SF_DSBCAPS_PRIMARYBUFFER)) {
        DWORD sz = d->dwSize < sizeof copy ? d->dwSize : sizeof copy;
        memcpy(&copy, d, sz);   /* don't write into the caller's struct */
        copy.dwFlags = (copy.dwFlags & ~SF_DSBCAPS_STICKYFOCUS) | SF_DSBCAPS_GLOBALFOCUS;
        if (InterlockedIncrement(&g_dsBuffers) <= 3) slog("BackgroundAudio: sound buffer flags 0x%lx -> 0x%lx", d->dwFlags, copy.dwFlags);
        if (d->dwSize > sizeof copy) return o_CreateSoundBuffer(ds, d, out, outer);   /* unknown layout: leave it */
        return o_CreateSoundBuffer(ds, &copy, out, outer);
    }
    return o_CreateSoundBuffer(ds, d, out, outer);
}

static HRESULT WINAPI h_DirectSoundCreate8(const GUID *dev, void **out, void *outer) {
    HRESULT hr = o_DirectSoundCreate8(dev, out, outer);
    if (SUCCEEDED(hr) && out && *out && !o_CreateSoundBuffer) {
        void **vt = *(void ***)*out;
        MH_STATUS a = MH_CreateHook(vt[3], (void *)h_CreateSoundBuffer, (void **)&o_CreateSoundBuffer);
        MH_STATUS b = a == MH_OK ? MH_EnableHook(vt[3]) : a;
        slog("BackgroundAudio: DirectSoundCreate8 -> CreateSoundBuffer hook %s / %s", MH_StatusToString(a), MH_StatusToString(b));
    }
    return hr;
}

/* Called when the game window is created (window.c): sound.act imports dsound.dll and .act files load before it. */
void hook_dsound(void) {
    HMODULE ds = GetModuleHandleA("dsound.dll");
    void *p = ds ? (void *)GetProcAddress(ds, "DirectSoundCreate8") : NULL;
    MH_STATUS a = p ? MH_CreateHook(p, (void *)h_DirectSoundCreate8, (void **)&o_DirectSoundCreate8) : MH_ERROR_FUNCTION_NOT_FOUND;
    MH_STATUS b = a == MH_OK ? MH_EnableHook(p) : a;
    slog("BackgroundAudio: DirectSoundCreate8 hook %s / %s (dsound.dll %p)", MH_StatusToString(a), MH_StatusToString(b), (void *)ds);
}

/* NoPowerThrottling: Windows 11 runs background processes as EcoQoS (lower clocks, efficiency cores, coarser
   timers) once their window loses focus. Opt the process out. */
static void no_power_throttling(void) {
    struct { ULONG Version, ControlMask, StateMask; } st = {1, 0x1 /* EXECUTION_SPEED */ | 0x4 /* IGNORE_TIMER_RESOLUTION */, 0};
    BOOL (WINAPI *spi)(HANDLE, int, void *, DWORD) =
        (BOOL (WINAPI *)(HANDLE, int, void *, DWORD))GetProcAddress(GetModuleHandleA("kernel32.dll"), "SetProcessInformation");
    BOOL ok = spi ? spi(GetCurrentProcess(), 4 /* ProcessPowerThrottling */, &st, sizeof st) : FALSE;
    slog("NoPowerThrottling: %s (error %lu)", ok ? "set" : "failed", ok ? 0 : GetLastError());
}

void install_focus_hooks(void) {
    if (cfg.always_active) {
        /* sub esp,0x14; push ebx/esi/edi; mov edi,[0x0051d99c] */
        if (!hook_checked("AlwaysActive: input read sh3.exe!0x004013d0", (void *)SH3_READ_INPUT,
                          "\x83\xec\x14\x53\x56\x57\x8b\x3d\x9c\xd9\x51\x00", 12, 0, NULL, 0, (void *)h_ReadInput, &o_ReadInput))
            cfg.always_active = 0;   /* the game keeps its own focus handling */
    }
    if (cfg.no_power_throttling) no_power_throttling();
}
