// screenshot.c - [Screenshot]: CTRL+F11 saves the picture as a PNG in a folder of the game folder.
// The game's own CTRL+F11 (sh3.exe Screenshot_SaveBMP, called from its window procedure) locks the backbuffer and
// saves the game's W x H, so it breaks whenever the real backbuffer isn't the game's size (output scaling,
// supersampling, widescreen, flip model). Sh3Fix takes the key over in its window subclass (window.c, no game bytes
// patched) and the game never sees it; [Screenshot] Enabled=0 leaves the key to the game.
//  - Capture (game thread, device.c present_game): the frame as it is shown, before Present, at the real backbuffer
//    size: Widescreen's full width, supersampling's downsampled result (the last halving target, without the black
//    bars ss_downsample may draw around it), never the pillarbox bars (those are only a destination rect). Read back
//    with GetRenderTargetData into a system-memory surface created for the shot and released right after (no
//    default-pool resource lives across Reset, no address space kept), then copied out as 24-bit BGR (the game's
//    backbuffer alpha is garbage). The game's render target, viewport and backbuffer contents are untouched.
//  - Encode and write (one worker thread, started on the first shot, never in DllMain): Windows Imaging Component's
//    PNG encoder, COM initialised on that thread only (multithreaded apartment). WIC works the same under Wine 7.0+ and
//    Proton (Wine's windowscodecs bundles libpng). If any WIC step fails, an uncompressed 24-bit BMP is written instead.
//    ole32 is loaded at run time, so the import table doesn't change.
//  - Files: SH3_<YYYY-MM-DD>_<HH-MM-SS>.png, _2, _3 ... when the name is taken (written to a .tmp, then renamed
//    without replacing). The folder is created if missing. One log line per shot (file, size, timings) or its failure.
// Up to 2 shots wait for the worker; a key press while both slots are busy is dropped (logged).
#include "sh3fix.h"
#define COBJMACROS
#include <wincodec.h>

/* GUIDs defined here (wincodec.h only declares them; no uuid/windowscodecs import libraries needed) */
static const GUID kClsidWicFactory = {0xcacaf262, 0x9370, 0x4615, {0xa1, 0x3b, 0x9f, 0x55, 0x39, 0xda, 0x4c, 0x0a}};
static const GUID kIidWicFactory = {0xec5ec8a9, 0xc395, 0x4314, {0x9c, 0x77, 0x54, 0xd7, 0xa9, 0x35, 0xff, 0x70}};
static const GUID kContainerPng = {0x1b7cfaf4, 0x713f, 0x473c, {0xbb, 0xcd, 0x61, 0x37, 0x42, 0x5f, 0xae, 0xaf}};
static const GUID kFormat24bppBGR = {0x6fddc324, 0x4e03, 0x4bfe, {0xb1, 0x85, 0x3d, 0x77, 0x76, 0x8d, 0xc9, 0x0c}};

typedef struct {
    BYTE *px;            /* top-down rows of 24-bit BGR, stride bytes apart (VirtualAlloc) */
    UINT w, h, stride;
    SYSTEMTIME when;     /* local time of the key press: the file name */
    double readMs;       /* game-thread readback and copy */
} Shot;

#define SHOT_QUEUE 2
static volatile LONG g_pending;          /* CTRL+F11 pressed, the next presented frame is saved */
static SYSTEMTIME g_pendingWhen;
static CRITICAL_SECTION g_qLock;
static Shot g_queue[SHOT_QUEUE];
static int g_qCount;                     /* shots waiting or being written (a slot is freed after its file is done) */
static HANDLE g_qEvent;                  /* auto-reset: a shot was queued */
static HANDLE g_worker;
static int g_started, g_startFailed;
static unsigned g_shots;

int shot_enabled(void) { return cfg.shot_enabled; }

/* window.c: CTRL+F11 went down (first press, not auto-repeat). */
void shot_request(void) {
    if (InterlockedCompareExchange(&g_pending, 1, 0) == 0) GetLocalTime(&g_pendingWhen);
}

static double ms_since(LARGE_INTEGER t0) {
    LARGE_INTEGER t; QueryPerformanceCounter(&t);
    return (double)(t.QuadPart - t0.QuadPart) * 1000.0 / (double)g_qpf.QuadPart;
}

/* ---------- worker: folder, names, PNG/BMP ---------- */
static WCHAR g_dir[MAX_PATH];   /* screenshot folder, no trailing backslash */

/* Creates every missing folder along path. Returns 1 if it exists as a folder afterwards. */
static int make_dirs(const WCHAR *path) {
    WCHAR b[MAX_PATH];
    size_t n = wcslen(path);
    if (n == 0 || n >= MAX_PATH) return 0;
    wcscpy(b, path);
    for (size_t i = 1; i <= n; i++) {
        if (b[i] != L'\\' && b[i] != L'/' && b[i] != 0) continue;
        if (b[i - 1] == L':') continue;                 /* "C:" */
        WCHAR c = b[i]; b[i] = 0;
        if (b[0]) CreateDirectoryW(b, NULL);            /* existing folders just fail */
        b[i] = c;
    }
    DWORD a = GetFileAttributesW(path);
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}

/* [Screenshot] Folder: relative to the game folder (sh3.exe's), or a full path. Empty = the game folder itself. */
static int resolve_dir(void) {
    WCHAR folder[MAX_PATH], exe[MAX_PATH];
    if (!MultiByteToWideChar(CP_ACP, 0, cfg.shot_folder, -1, folder, MAX_PATH)) folder[0] = 0;
    size_t n = wcslen(folder);
    while (n && (folder[n - 1] == L'\\' || folder[n - 1] == L'/' || folder[n - 1] == L' ')) folder[--n] = 0;
    int absolute = (folder[0] && folder[1] == L':') || folder[0] == L'\\' || folder[0] == L'/';
    if (absolute) wcscpy(g_dir, folder);
    else {
        DWORD len = GetModuleFileNameW(NULL, exe, MAX_PATH);
        if (!len || len >= MAX_PATH) return 0;
        WCHAR *slash = wcsrchr(exe, L'\\');
        if (slash) *slash = 0;
        if (wcslen(exe) + 1 + n >= MAX_PATH) return 0;
        wcscpy(g_dir, exe);
        if (n) { wcscat(g_dir, L"\\"); wcscat(g_dir, folder); }
    }
    return make_dirs(g_dir);
}

static void to_ansi(const WCHAR *w, char *out, int size) {
    if (!WideCharToMultiByte(CP_ACP, 0, w, -1, out, size, NULL, NULL)) lstrcpynA(out, "?", size);
}

/* COM through ole32 loaded at run time */
static HRESULT (WINAPI *p_CoInitializeEx)(LPVOID, DWORD);
static HRESULT (WINAPI *p_CoCreateInstance)(REFCLSID, LPUNKNOWN, DWORD, REFIID, LPVOID *);
static IWICImagingFactory *g_wic;
static HRESULT g_wicErr;
static const char *g_wicStep = "";

static void wic_init(void) {
    HMODULE ole = LoadLibraryW(L"ole32.dll");
    if (ole) {
        p_CoInitializeEx = (HRESULT (WINAPI *)(LPVOID, DWORD))GetProcAddress(ole, "CoInitializeEx");
        p_CoCreateInstance = (HRESULT (WINAPI *)(REFCLSID, LPUNKNOWN, DWORD, REFIID, LPVOID *))GetProcAddress(ole, "CoCreateInstance");
    }
    if (!p_CoInitializeEx || !p_CoCreateInstance) { g_wicStep = "ole32.dll"; g_wicErr = E_NOTIMPL; return; }
    HRESULT hr = p_CoInitializeEx(NULL, COINIT_MULTITHREADED);
    if (FAILED(hr)) { g_wicStep = "CoInitializeEx"; g_wicErr = hr; return; }
    hr = p_CoCreateInstance(&kClsidWicFactory, NULL, CLSCTX_INPROC_SERVER, &kIidWicFactory, (void **)&g_wic);
    if (FAILED(hr) || !g_wic) { g_wic = NULL; g_wicStep = "WIC factory"; g_wicErr = hr; }
}

/* Writes the shot as a PNG to path. On failure sets g_wicStep/g_wicErr and returns 0 (path may be left behind). */
static int write_png(const Shot *s, const WCHAR *path) {
    IWICStream *st = NULL;
    IWICBitmapEncoder *enc = NULL;
    IWICBitmapFrameEncode *fr = NULL;
    IPropertyBag2 *props = NULL;
    HRESULT hr;
    WICPixelFormatGUID pf = kFormat24bppBGR;
    if (!g_wic) return 0;
#define STEP(name, call) do { g_wicStep = name; hr = (call); if (FAILED(hr)) goto done; } while (0)
    STEP("CreateStream", IWICImagingFactory_CreateStream(g_wic, &st));
    STEP("InitializeFromFilename", IWICStream_InitializeFromFilename(st, path, GENERIC_WRITE));
    STEP("CreateEncoder", IWICImagingFactory_CreateEncoder(g_wic, &kContainerPng, NULL, &enc));
    STEP("encoder Initialize", IWICBitmapEncoder_Initialize(enc, (IStream *)st, WICBitmapEncoderNoCache));
    STEP("CreateNewFrame", IWICBitmapEncoder_CreateNewFrame(enc, &fr, &props));
    STEP("frame Initialize", IWICBitmapFrameEncode_Initialize(fr, props));
    STEP("SetSize", IWICBitmapFrameEncode_SetSize(fr, s->w, s->h));
    STEP("SetPixelFormat", IWICBitmapFrameEncode_SetPixelFormat(fr, &pf));
    if (memcmp(&pf, &kFormat24bppBGR, sizeof pf)) { g_wicStep = "SetPixelFormat (24bppBGR refused)"; hr = E_FAIL; goto done; }
    STEP("WritePixels", IWICBitmapFrameEncode_WritePixels(fr, s->h, s->stride, s->stride * s->h, s->px));
    STEP("frame Commit", IWICBitmapFrameEncode_Commit(fr));
    STEP("encoder Commit", IWICBitmapEncoder_Commit(enc));
#undef STEP
done:
    if (props) IPropertyBag2_Release(props);
    if (fr) IWICBitmapFrameEncode_Release(fr);
    if (enc) IWICBitmapEncoder_Release(enc);
    if (st) IWICStream_Release(st);            /* closes the file */
    g_wicErr = hr;
    return SUCCEEDED(hr);
}

/* Uncompressed 24-bit BMP (bottom-up rows; the shot's stride is already 4-byte aligned). */
static int write_bmp(const Shot *s, const WCHAR *path) {
    HANDLE f = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE) return 0;
    BITMAPFILEHEADER fh = {0};
    BITMAPINFOHEADER ih = {0};
    DWORD img = s->stride * s->h, wr;
    fh.bfType = 0x4d42; fh.bfOffBits = sizeof fh + sizeof ih; fh.bfSize = fh.bfOffBits + img;
    ih.biSize = sizeof ih; ih.biWidth = (LONG)s->w; ih.biHeight = (LONG)s->h; ih.biPlanes = 1; ih.biBitCount = 24;
    ih.biCompression = BI_RGB; ih.biSizeImage = img;
    int ok = WriteFile(f, &fh, sizeof fh, &wr, NULL) && wr == sizeof fh && WriteFile(f, &ih, sizeof ih, &wr, NULL) && wr == sizeof ih;
    for (UINT y = s->h; ok && y-- > 0;)
        ok = WriteFile(f, s->px + (size_t)y * s->stride, s->stride, &wr, NULL) && wr == s->stride;
    CloseHandle(f);
    return ok;
}

static void save_shot(const Shot *s) {
    WCHAR base[MAX_PATH], tmp[MAX_PATH], path[MAX_PATH];
    char shown[MAX_PATH];
    LARGE_INTEGER t0; QueryPerformanceCounter(&t0);
    static int logged;
    int dirOk = resolve_dir();   /* every shot: the folder may have been deleted meanwhile */
    if (!logged++) { to_ansi(g_dir, shown, sizeof shown); slog("screenshot: folder %s", shown); }
    if (!dirOk) { slog("screenshot not saved: the folder could not be created ([Screenshot] Folder=%s)", cfg.shot_folder); return; }
    const SYSTEMTIME *t = &s->when;
    if (_snwprintf(base, MAX_PATH, L"%s\\SH3_%04u-%02u-%02u_%02u-%02u-%02u", g_dir, t->wYear, t->wMonth, t->wDay,
                   t->wHour, t->wMinute, t->wSecond) < 0 || wcslen(base) + 8 >= MAX_PATH) {
        slog("screenshot not saved: folder path too long"); return;
    }
    _snwprintf(tmp, MAX_PATH, L"%s.tmp", base);
    const WCHAR *ext = L"png";
    char why[128] = "";
    if (!write_png(s, tmp)) {
        snprintf(why, sizeof why, " (PNG failed at %s: 0x%08lx; BMP instead)", g_wicStep, (unsigned long)g_wicErr);
        ext = L"bmp";
        if (!write_bmp(s, tmp)) {
            DWORD e = GetLastError();
            DeleteFileW(tmp);
            slog("screenshot not saved: writing failed%s, BMP error %lu", why, e);
            return;
        }
    }
    int done = 0;
    for (int i = 1; i <= 999 && !done; i++) {
        if (i == 1) _snwprintf(path, MAX_PATH, L"%s.%s", base, ext);
        else _snwprintf(path, MAX_PATH, L"%s_%d.%s", base, i, ext);
        if (MoveFileExW(tmp, path, 0)) done = 1;   /* never replaces an existing file */
        else if (GetLastError() != ERROR_ALREADY_EXISTS && GetLastError() != ERROR_FILE_EXISTS) break;
    }
    if (!done) {
        DWORD e = GetLastError();
        DeleteFileW(tmp);
        slog("screenshot not saved: renaming the file failed (error %lu)%s", e, why);
        return;
    }
    to_ansi(path, shown, sizeof shown);
    slog("screenshot %u: %s %ux%u, readback %.1f ms, write %.0f ms%s", ++g_shots, shown, s->w, s->h, s->readMs, ms_since(t0), why);
}

static DWORD WINAPI shot_thread(LPVOID unused) {
    (void)unused;
    wic_init();
    if (!g_wic) slog("screenshot: WIC not available (%s: 0x%08lx), shots are saved as BMP", g_wicStep, (unsigned long)g_wicErr);
    for (;;) {
        WaitForSingleObject(g_qEvent, INFINITE);
        for (;;) {
            Shot s;
            EnterCriticalSection(&g_qLock);
            if (!g_qCount) { LeaveCriticalSection(&g_qLock); break; }
            s = g_queue[0];
            LeaveCriticalSection(&g_qLock);
            save_shot(&s);
            VirtualFree(s.px, 0, MEM_RELEASE);
            EnterCriticalSection(&g_qLock);
            for (int i = 1; i < g_qCount; i++) g_queue[i - 1] = g_queue[i];
            g_qCount--;
            LeaveCriticalSection(&g_qLock);
        }
    }
    return 0;
}

static int start_worker(void) {
    if (g_started) return 1;
    if (g_startFailed) return 0;
    InitializeCriticalSection(&g_qLock);
    g_qEvent = CreateEventA(NULL, FALSE, FALSE, NULL);
    g_worker = g_qEvent ? CreateThread(NULL, 0, shot_thread, NULL, 0, NULL) : NULL;
    if (!g_worker) { g_startFailed = 1; slog("screenshot: worker thread not created (error %lu), screenshots off", GetLastError()); return 0; }
    g_started = 1;
    return 1;
}

/* ---------- game thread: readback ---------- */
/* Copies one row of the locked surface into 24-bit BGR. Returns 0 for formats it doesn't know. */
static int row_to_bgr(D3DFORMAT f, const BYTE *src, BYTE *dst, UINT w) {
    switch (f) {
    case D3DFMT_A8R8G8B8: case D3DFMT_X8R8G8B8:
        for (UINT x = 0; x < w; x++, src += 4, dst += 3) { dst[0] = src[0]; dst[1] = src[1]; dst[2] = src[2]; }
        return 1;
    case D3DFMT_A2R10G10B10:
        for (UINT x = 0; x < w; x++, src += 4, dst += 3) {
            DWORD p = *(const DWORD *)src;
            dst[0] = (BYTE)((p >> 2) & 0xff); dst[1] = (BYTE)((p >> 12) & 0xff); dst[2] = (BYTE)((p >> 22) & 0xff);
        }
        return 1;
    case D3DFMT_R5G6B5:
        for (UINT x = 0; x < w; x++, src += 2, dst += 3) {
            WORD p = *(const WORD *)src; BYTE b = p & 31, g = (p >> 5) & 63, r = p >> 11;
            dst[0] = (BYTE)(b << 3 | b >> 2); dst[1] = (BYTE)(g << 2 | g >> 4); dst[2] = (BYTE)(r << 3 | r >> 2);
        }
        return 1;
    case D3DFMT_X1R5G5B5: case D3DFMT_A1R5G5B5:
        for (UINT x = 0; x < w; x++, src += 2, dst += 3) {
            WORD p = *(const WORD *)src; BYTE b = p & 31, g = (p >> 5) & 31, r = (p >> 10) & 31;
            dst[0] = (BYTE)(b << 3 | b >> 2); dst[1] = (BYTE)(g << 3 | g >> 2); dst[2] = (BYTE)(r << 3 | r >> 2);
        }
        return 1;
    default:
        return 0;
    }
}

/* device.c present_game, before Present: img is the surface holding the frame as shown (the last supersampling
   halving target), or NULL for the backbuffer. Does nothing unless CTRL+F11 was pressed. */
void shot_frame(IDirect3DDevice9 *dev, IDirect3DSurface9 *img) {
    if (!cfg.shot_enabled || !g_pending) return;
    InterlockedExchange(&g_pending, 0);
    LARGE_INTEGER t0; QueryPerformanceCounter(&t0);
    if (!start_worker()) return;
    EnterCriticalSection(&g_qLock);
    int full = g_qCount >= SHOT_QUEUE;
    LeaveCriticalSection(&g_qLock);
    if (full) { slog("screenshot skipped: %d shots still being written", SHOT_QUEUE); return; }

    IDirect3DSurface9 *src = img, *sys = NULL;
    const char *fail = NULL;
    HRESULT hr = D3D_OK;
    Shot s;
    memset(&s, 0, sizeof s);
    s.when = g_pendingWhen;
    if (src) IDirect3DSurface9_AddRef(src);
    else if (FAILED(hr = IDirect3DDevice9_GetBackBuffer(dev, 0, 0, D3DBACKBUFFER_TYPE_MONO, &src)) || !src) { src = NULL; fail = "GetBackBuffer"; goto out; }
    D3DSURFACE_DESC dd;
    if (FAILED(hr = IDirect3DSurface9_GetDesc(src, &dd))) { fail = "GetDesc"; goto out; }
    if (FAILED(hr = IDirect3DDevice9_CreateOffscreenPlainSurface(dev, dd.Width, dd.Height, dd.Format, D3DPOOL_SYSTEMMEM, &sys, NULL)) || !sys) {
        sys = NULL; fail = "CreateOffscreenPlainSurface"; goto out;
    }
    if (FAILED(hr = IDirect3DDevice9_GetRenderTargetData(dev, src, sys))) { fail = "GetRenderTargetData"; goto out; }
    D3DLOCKED_RECT lr;
    if (FAILED(hr = IDirect3DSurface9_LockRect(sys, &lr, NULL, D3DLOCK_READONLY))) { fail = "LockRect"; goto out; }
    s.w = dd.Width; s.h = dd.Height; s.stride = (dd.Width * 3 + 3) & ~3u;
    s.px = VirtualAlloc(NULL, (SIZE_T)s.stride * s.h, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!s.px) fail = "out of memory";
    for (UINT y = 0; s.px && y < s.h; y++)
        if (!row_to_bgr(dd.Format, (const BYTE *)lr.pBits + (size_t)y * lr.Pitch, s.px + (size_t)y * s.stride, s.w)) {
            fail = "unsupported backbuffer format"; hr = dd.Format; break;
        }
    IDirect3DSurface9_UnlockRect(sys);
out:
    if (sys) IDirect3DSurface9_Release(sys);
    if (src) IDirect3DSurface9_Release(src);
    if (fail) {
        if (s.px) VirtualFree(s.px, 0, MEM_RELEASE);
        slog("screenshot failed: %s (0x%08lx)", fail, (unsigned long)hr);
        return;
    }
    s.readMs = ms_since(t0);
    EnterCriticalSection(&g_qLock);
    g_queue[g_qCount++] = s;
    LeaveCriticalSection(&g_qLock);
    SetEvent(g_qEvent);
}
