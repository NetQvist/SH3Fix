// Smoke test for the built SH3Fix.act: loads System32's d3d9.dll, then the .act by its own path (next to its
// sh3fix.ini) as sh3.exe's .act loader does, creates a "3D-Engine" window and drives a real D3D9 device from
// System32's (hooked) Direct3DCreate9 through the hooked calls (CreateDevice, SetViewport,
// SetTransform, StretchRect, SetRenderTarget, Clear, Present, Reset) and managed textures/buffers the way the game uses
// them (lock, fill, draw, Reset, read back; on a 9Ex device, [System] D3D9Ex, they must come out in the default pool). Catches wiring mistakes the unit tests can't:
// wrong vtable indices, hooks not enabled, crashes in DllMain.
// Usage: smoke.exe <path to SH3Fix.act> <plain|scaled|ws|aniso> [expected real width height]
//   The test folder's sh3fix.ini must set Borderless=0 (the window stays hidden).
//   plain: real backbuffer = game size (1920x1080); scaled: the given size; ws: the primary monitor if wider than 16:9.
// Image base 0x01000000 (see run_tests.ps1): the plugin's fixed sh3.exe addresses must not point into this exe.
#include <windows.h>
#include <d3d9.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

static int g_fail;
#define CHECK(c, ...) do { if (!(c)) { g_fail++; printf("FAIL line %d: %s: ", __LINE__, #c); printf(__VA_ARGS__); printf("\n"); } } while (0)

static LRESULT CALLBACK wndproc(HWND h, UINT m, WPARAM w, LPARAM l) { return DefWindowProcA(h, m, w, l); }

static void game_pp(D3DPRESENT_PARAMETERS *p, HWND w) {   /* what the game asks for: fullscreen 1024x768 at 60 Hz */
    memset(p, 0, sizeof *p);
    p->BackBufferWidth = 1024; p->BackBufferHeight = 768; p->BackBufferFormat = getenv("SMOKE_SHOW") ? D3DFMT_A8R8G8B8 : D3DFMT_X8R8G8B8; p->BackBufferCount = 1;   /* the game's is A8R8G8B8 */
    p->SwapEffect = D3DSWAPEFFECT_DISCARD; p->hDeviceWindow = w; p->Windowed = FALSE;
    p->EnableAutoDepthStencil = TRUE; p->AutoDepthStencilFormat = D3DFMT_D24S8;
    p->FullScreen_RefreshRateInHz = 60; p->PresentationInterval = D3DPRESENT_INTERVAL_IMMEDIATE;
}

static void bb_size(IDirect3DDevice9 *d, UINT *w, UINT *h) {
    IDirect3DSurface9 *s = NULL; D3DSURFACE_DESC dd = {0};
    if (SUCCEEDED(IDirect3DDevice9_GetBackBuffer(d, 0, 0, D3DBACKBUFFER_TYPE_MONO, &s)) && s) {
        IDirect3DSurface9_GetDesc(s, &dd); IDirect3DSurface9_Release(s);
    }
    *w = dd.Width; *h = dd.Height;
}

static void frame(IDirect3DDevice9 *d, UINT rw, UINT rh) {
    D3DVIEWPORT9 v = {0, 0, 1920, 1080, 0, 1}, got = {0};
    HRESULT hr = IDirect3DDevice9_SetViewport(d, &v);
    CHECK(SUCCEEDED(hr), "SetViewport 0x%lx", hr);
    IDirect3DDevice9_GetViewport(d, &got);
    CHECK(got.Width == rw && got.Height == rh, "full viewport became %lux%lu, expected %ux%u", got.Width, got.Height, rw, rh);
    hr = IDirect3DDevice9_Clear(d, 0, NULL, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, 0xff203040, 1.0f, 0);
    CHECK(SUCCEEDED(hr), "Clear 0x%lx", hr);
    /* loading-screen refit: the first projection with no stream bound becomes the reference */
    D3DMATRIX m = {{{2, 0, 0, 0, 0, 3, 0, 0, 0, 0, 1, 0, 0.5f, 0.25f, 0, 1}}}, out;
    IDirect3DDevice9_SetStreamSource(d, 0, NULL, 0, 0);
    hr = IDirect3DDevice9_SetTransform(d, D3DTS_PROJECTION, &m);
    CHECK(SUCCEEDED(hr), "SetTransform 0x%lx", hr);
    IDirect3DDevice9_GetTransform(d, D3DTS_PROJECTION, &out);
    CHECK(out._41 > 0.0439f && out._41 < 0.0441f && out._11 > 3.74f && out._11 < 3.76f, "loading-screen projection _11=%f _41=%f", out._11, out._41);
    /* sun glare probe style copy and a render target switch */
    IDirect3DSurface9 *rt = NULL, *bb = NULL;
    hr = IDirect3DDevice9_CreateRenderTarget(d, 32, 32, D3DFMT_X8R8G8B8, D3DMULTISAMPLE_NONE, 0, FALSE, &rt, NULL);
    CHECK(SUCCEEDED(hr), "CreateRenderTarget 0x%lx", hr);
    IDirect3DDevice9_GetBackBuffer(d, 0, 0, D3DBACKBUFFER_TYPE_MONO, &bb);
    if (rt && bb) {
        RECT sr = {500, 500, 532, 532}, dr = {0, 0, 32, 32};
        hr = IDirect3DDevice9_StretchRect(d, bb, &sr, rt, &dr, D3DTEXF_POINT);
        CHECK(SUCCEEDED(hr), "StretchRect 0x%lx", hr);
        hr = IDirect3DDevice9_SetRenderTarget(d, 0, rt);
        CHECK(SUCCEEDED(hr), "SetRenderTarget rt 0x%lx", hr);
        D3DVIEWPORT9 small = {0, 0, 32, 32, 0, 1};
        IDirect3DDevice9_SetViewport(d, &small);
        IDirect3DDevice9_GetViewport(d, &got);
        CHECK(got.Width == 32, "viewport on a render target mapped to %lu", got.Width);
        IDirect3DDevice9_SetRenderTarget(d, 0, bb);
        IDirect3DDevice9_SetViewport(d, &v);
    }
    if (bb) IDirect3DSurface9_Release(bb);
    if (rt) IDirect3DSurface9_Release(rt);
    IDirect3DDevice9_BeginScene(d);
    IDirect3DDevice9_EndScene(d);
    hr = IDirect3DDevice9_Present(d, NULL, NULL, NULL, NULL);
    CHECK(SUCCEEDED(hr), "Present 0x%lx", hr);
    RECT full = {0, 0, 1920, 1080};
    hr = IDirect3DDevice9_Present(d, &full, &full, NULL, NULL);   /* Kernel's explicit full rects */
    CHECK(SUCCEEDED(hr), "Present rects 0x%lx", hr);
}

static const GUID k_IID_Dev9Ex = {0xb18b10ce, 0x2649, 0x405a, {0x87, 0x0f, 0x95, 0xf7, 0x77, 0xd4, 0x31, 0x3a}};
static int is_ex(IDirect3DDevice9 *d) {
    void *x = NULL;
    if (FAILED(IDirect3DDevice9_QueryInterface(d, &k_IID_Dev9Ex, &x)) || !x) return 0;
    ((IUnknown *)x)->lpVtbl->Release((IUnknown *)x);
    return 1;
}
/* Managed resources as Kernel.dll creates them: a mipmapped DXT1 texture filled level by level, a cube texture,
   a vertex and an index buffer. Created before Reset, checked again after it (create=0). */
static IDirect3DTexture9 *g_mt; static IDirect3DCubeTexture9 *g_mc; static IDirect3DVertexBuffer9 *g_mv; static IDirect3DIndexBuffer9 *g_mi;
/* What a level of a texture really shows, through StretchRect to a render target and GetRenderTargetData
   (D3DPOOL_DEFAULT textures only: on a 9Ex device, [System] D3D9Ex). */
static D3DCOLOR shown(IDirect3DDevice9 *d, IDirect3DTexture9 *t, UINT level) {
    IDirect3DSurface9 *ts = NULL, *rt = NULL, *sys = NULL; D3DCOLOR c = 0xdeadbeef;
    IDirect3DTexture9_GetSurfaceLevel(t, level, &ts);
    IDirect3DDevice9_CreateRenderTarget(d, 16, 16, D3DFMT_A8R8G8B8, D3DMULTISAMPLE_NONE, 0, TRUE, &rt, NULL);
    IDirect3DDevice9_CreateOffscreenPlainSurface(d, 16, 16, D3DFMT_A8R8G8B8, D3DPOOL_SYSTEMMEM, &sys, NULL);
    if (ts && rt && sys) {
        HRESULT hr = IDirect3DDevice9_StretchRect(d, ts, NULL, rt, NULL, D3DTEXF_POINT);
        CHECK(SUCCEEDED(hr), "StretchRect from texture level %u 0x%lx", level, hr);
        hr = IDirect3DDevice9_GetRenderTargetData(d, rt, sys);
        D3DLOCKED_RECT lr;
        if (SUCCEEDED(hr) && SUCCEEDED(IDirect3DSurface9_LockRect(sys, &lr, NULL, D3DLOCK_READONLY))) {
            c = *(D3DCOLOR *)lr.pBits; IDirect3DSurface9_UnlockRect(sys);
        }
    }
    if (ts) IDirect3DSurface9_Release(ts);
    if (rt) IDirect3DSurface9_Release(rt);
    if (sys) IDirect3DSurface9_Release(sys);
    return c;
}
static void fill(D3DLOCKED_RECT *lr, UINT w, UINT h, D3DCOLOR c) {
    for (UINT y = 0; y < h; y++) for (UINT x = 0; x < w; x++) ((D3DCOLOR *)((BYTE *)lr->pBits + y * lr->Pitch))[x] = c;
}
/* A 32x32 A8R8G8B8 texture with 2 levels, filled the way Kernel's loader and D3DX's mip filter do it: level 0,
   then level 1 written while level 0 is locked for reading. On a 9Ex device the levels are checked on screen. */
static IDirect3DTexture9 *g_ma;
static void colours(IDirect3DDevice9 *d, int create, int ex) {
    HRESULT hr;
    if (create) {
        hr = IDirect3DDevice9_CreateTexture(d, 32, 32, 2, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &g_ma, NULL);
        CHECK(SUCCEEDED(hr), "managed A8R8G8B8 CreateTexture 0x%lx", hr);
        if (!g_ma) return;
        D3DLOCKED_RECT l0, l1;
        hr = IDirect3DTexture9_LockRect(g_ma, 0, &l0, NULL, 0);
        CHECK(SUCCEEDED(hr), "level 0 LockRect 0x%lx", hr);
        if (SUCCEEDED(hr)) { fill(&l0, 32, 32, 0xff336699); IDirect3DTexture9_UnlockRect(g_ma, 0); }
        IDirect3DSurface9 *s0 = NULL;   /* D3DX: the level surfaces, level 0 read while level 1 is written */
        IDirect3DTexture9_GetSurfaceLevel(g_ma, 0, &s0);
        hr = s0 ? IDirect3DSurface9_LockRect(s0, &l0, NULL, D3DLOCK_READONLY) : E_FAIL;
        CHECK(SUCCEEDED(hr), "level 0 surface LockRect (read) 0x%lx", hr);
        if (SUCCEEDED(hr)) {
            CHECK(*(D3DCOLOR *)l0.pBits == 0xff336699, "level 0 reads back 0x%08lx", *(D3DCOLOR *)l0.pBits);
            hr = IDirect3DTexture9_LockRect(g_ma, 1, &l1, NULL, 0);
            CHECK(SUCCEEDED(hr), "level 1 LockRect 0x%lx", hr);
            if (SUCCEEDED(hr)) { fill(&l1, 16, 16, *(D3DCOLOR *)l0.pBits ^ 0x00aaff00); IDirect3DTexture9_UnlockRect(g_ma, 1); }
            IDirect3DSurface9_UnlockRect(s0);
        }
        if (s0) IDirect3DSurface9_Release(s0);
    }
    if (!g_ma || !ex) return;
    D3DCOLOR c0 = shown(d, g_ma, 0), c1 = shown(d, g_ma, 1);
    CHECK(c0 == 0xff336699, "level 0 shows 0x%08lx (%s)", c0, create ? "after upload" : "after Reset");
    CHECK(c1 == (0xff336699 ^ 0x00aaff00), "level 1 shows 0x%08lx (%s)", c1, create ? "after upload" : "after Reset");
    if (!create) {   /* written again later (Bink video style): a new staging copy, uploaded again */
        D3DLOCKED_RECT l0; RECT r = {0, 0, 32, 32};
        hr = IDirect3DTexture9_LockRect(g_ma, 0, &l0, &r, 0);
        CHECK(SUCCEEDED(hr), "level 0 LockRect again 0x%lx", hr);
        if (SUCCEEDED(hr)) { fill(&l0, 32, 32, 0xff00ff00); IDirect3DTexture9_UnlockRect(g_ma, 0); }
        c0 = shown(d, g_ma, 0);
        CHECK(c0 == 0xff00ff00, "level 0 shows 0x%08lx after writing it again", c0);
    }
}

static void managed(IDirect3DDevice9 *d, int create) {
    int ex = is_ex(d);
    D3DPOOL want = ex ? D3DPOOL_DEFAULT : D3DPOOL_MANAGED;
    HRESULT hr;
    colours(d, create, ex);
    if (create) {
        hr = IDirect3DDevice9_CreateTexture(d, 64, 64, 0, 0, D3DFMT_DXT1, D3DPOOL_MANAGED, &g_mt, NULL);
        CHECK(SUCCEEDED(hr), "managed CreateTexture 0x%lx", hr);
        hr = IDirect3DDevice9_CreateCubeTexture(d, 16, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &g_mc, NULL);
        CHECK(SUCCEEDED(hr), "managed CreateCubeTexture 0x%lx", hr);
        hr = IDirect3DDevice9_CreateVertexBuffer(d, 3 * 16, 0, D3DFVF_XYZRHW, D3DPOOL_MANAGED, &g_mv, NULL);
        CHECK(SUCCEEDED(hr), "managed CreateVertexBuffer 0x%lx", hr);
        hr = IDirect3DDevice9_CreateIndexBuffer(d, 6, 0, D3DFMT_INDEX16, D3DPOOL_MANAGED, &g_mi, NULL);
        CHECK(SUCCEEDED(hr), "managed CreateIndexBuffer 0x%lx", hr);
    }
    if (!g_mt || !g_mc || !g_mv || !g_mi) return;
    D3DSURFACE_DESC sd; IDirect3DTexture9_GetLevelDesc(g_mt, 0, &sd);
    /* D3D9Ex=1: static default textures that report MANAGED (their contents are not kept for reading after the
       upload); D3D9Ex=2: dynamic default textures */
    int staging = ex && sd.Pool == D3DPOOL_MANAGED;
    CHECK(ex ? sd.Pool == D3DPOOL_MANAGED || sd.Pool == D3DPOOL_DEFAULT : sd.Pool == D3DPOOL_MANAGED, "texture pool %d", sd.Pool);
    if (create) printf("textures: %s\n", !ex ? "managed" : staging ? "static default + staging" : "dynamic default");
    D3DVERTEXBUFFER_DESC vd; IDirect3DVertexBuffer9_GetDesc(g_mv, &vd);
    CHECK(vd.Pool == want, "vertex buffer pool %d, expected %d", vd.Pool, want);
    DWORD levels = IDirect3DTexture9_GetLevelCount(g_mt);
    for (DWORD l = 0; l < levels && !(staging && !create); l++) {
        D3DLOCKED_RECT lr;
        hr = IDirect3DTexture9_LockRect(g_mt, l, &lr, NULL, create ? 0 : D3DLOCK_READONLY);
        CHECK(SUCCEEDED(hr), "texture level %lu LockRect 0x%lx", l, hr);
        if (FAILED(hr)) continue;
        if (create) memset(lr.pBits, 0x40 + (int)l, 8);
        else CHECK(((BYTE *)lr.pBits)[0] == 0x40 + l, "texture level %lu content lost after Reset", l);
        IDirect3DTexture9_UnlockRect(g_mt, l);
    }
    D3DLOCKED_RECT cr;
    hr = IDirect3DCubeTexture9_LockRect(g_mc, D3DCUBEMAP_FACE_NEGATIVE_Z, 0, &cr, NULL, 0);
    CHECK(SUCCEEDED(hr), "cube LockRect 0x%lx", hr);
    if (SUCCEEDED(hr)) IDirect3DCubeTexture9_UnlockRect(g_mc, D3DCUBEMAP_FACE_NEGATIVE_Z, 0);
    float *v = NULL;
    hr = IDirect3DVertexBuffer9_Lock(g_mv, 0, 0, (void **)&v, 0);
    CHECK(SUCCEEDED(hr) && v, "vertex buffer Lock 0x%lx", hr);
    if (SUCCEEDED(hr) && v) {
        if (create) { float t[12] = {0, 0, 0, 1, 100, 0, 0, 1, 0, 100, 0, 1}; memcpy(v, t, sizeof t); }
        else CHECK(v[4] == 100.0f, "vertex buffer content lost after Reset");
        IDirect3DVertexBuffer9_Unlock(g_mv);
    }
    WORD *ix = NULL;
    hr = IDirect3DIndexBuffer9_Lock(g_mi, 0, 0, (void **)&ix, 0);
    CHECK(SUCCEEDED(hr) && ix, "index buffer Lock 0x%lx", hr);
    if (SUCCEEDED(hr) && ix) { if (create) { ix[0] = 0; ix[1] = 1; ix[2] = 2; } IDirect3DIndexBuffer9_Unlock(g_mi); }
    IDirect3DDevice9_BeginScene(d);
    IDirect3DDevice9_SetTexture(d, 0, (IDirect3DBaseTexture9 *)g_mt);
    IDirect3DDevice9_SetFVF(d, D3DFVF_XYZRHW);
    IDirect3DDevice9_SetStreamSource(d, 0, g_mv, 0, 16);
    IDirect3DDevice9_SetIndices(d, g_mi);
    hr = IDirect3DDevice9_DrawIndexedPrimitive(d, D3DPT_TRIANGLELIST, 0, 0, 3, 0, 1);
    CHECK(SUCCEEDED(hr), "DrawIndexedPrimitive 0x%lx", hr);
    IDirect3DDevice9_SetTexture(d, 0, NULL);
    IDirect3DDevice9_SetStreamSource(d, 0, NULL, 0, 0);
    IDirect3DDevice9_SetIndices(d, NULL);
    IDirect3DDevice9_EndScene(d);
}

/* SMOKE_SHOW=1: show the window, draw left half red / right half green across the real backbuffer, present a few
   frames and read what reached the screen (GetFrontBufferData): checks the picture's placement through the
   normal and the flip-model ([System] FlipModel) present paths. Needs the desktop (not run by run_tests.ps1). */
static DWORD screen_at(IDirect3DDevice9 *d, HWND w, int x, int y) {
    WINDOWINFO wi = {sizeof wi}; GetWindowInfo(w, &wi);   /* not ClientToScreen: the plugin remaps it for this exe */
    POINT p = {wi.rcClient.left + x, wi.rcClient.top + y};
    if (getenv("SMOKE_GDI")) {   /* what the desktop composition shows */
        HDC dc = GetDC(NULL); COLORREF g = GetPixel(dc, p.x, p.y); ReleaseDC(NULL, dc);
        return (DWORD)GetRValue(g) << 16 | (DWORD)GetGValue(g) << 8 | GetBValue(g);
    }
    D3DDISPLAYMODE dm; IDirect3DDevice9_GetDisplayMode(d, 0, &dm);
    MONITORINFO mi = {sizeof mi}; GetMonitorInfoA(MonitorFromWindow(w, MONITOR_DEFAULTTOPRIMARY), &mi);
    IDirect3DSurface9 *s = NULL; DWORD c = 0xdeadbeef; D3DLOCKED_RECT lr;
    if (FAILED(IDirect3DDevice9_CreateOffscreenPlainSurface(d, dm.Width, dm.Height, D3DFMT_A8R8G8B8, D3DPOOL_SYSTEMMEM, &s, NULL))) return c;
    if (SUCCEEDED(IDirect3DDevice9_GetFrontBufferData(d, 0, s)) && SUCCEEDED(IDirect3DSurface9_LockRect(s, &lr, NULL, D3DLOCK_READONLY))) {
        c = ((DWORD *)((BYTE *)lr.pBits + (p.y - mi.rcMonitor.top) * lr.Pitch))[p.x - mi.rcMonitor.left] & 0xffffff;
        IDirect3DSurface9_UnlockRect(s);
    }
    IDirect3DSurface9_Release(s);
    return c;
}
static void show_check(IDirect3DDevice9 *d, HWND w, UINT rw, UINT rh) {
    ShowWindow(w, SW_SHOWNORMAL); SetWindowPos(w, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE);
    WINDOWINFO wi = {sizeof wi};
    int frames = getenv("SMOKE_FRAMES") ? atoi(getenv("SMOKE_FRAMES")) : 60;
    /* each frame: black, then a white bar (1/10 of the width) moving left to right; at the end only the last
       bar position may be white on screen */
    for (int f = 0; f < frames; f++) {
        MSG m; while (PeekMessageA(&m, NULL, 0, 0, PM_REMOVE)) DispatchMessageA(&m);
        /* drawn like the game: viewport, Clear, BeginScene, a pretransformed quad, EndScene */
        float x0 = (float)((rw * 9 / 10) * (UINT)f / (UINT)(frames - 1)), x1 = x0 + (float)(rw / 10);
        struct { float x, y, z, rhw; DWORD c; } q[4] = {
            {x0, 0, 0.5f, 1, 0xffffffff}, {x1, 0, 0.5f, 1, 0xffffffff}, {x0, (float)rh, 0.5f, 1, 0xffffffff}, {x1, (float)rh, 0.5f, 1, 0xffffffff}};
        D3DVIEWPORT9 vp = {0, 0, rw, rh, 0, 1};
        if (f == 0) IDirect3DDevice9_SetViewport(d, &vp);   /* once, like the game: it relies on the device keeping it */
        IDirect3DDevice9_Clear(d, 0, NULL, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, 0x00000000, 1.0f, 0);
        IDirect3DDevice9_BeginScene(d);
        IDirect3DDevice9_SetFVF(d, D3DFVF_XYZRHW | D3DFVF_DIFFUSE);
        IDirect3DDevice9_SetTexture(d, 0, NULL);
        IDirect3DDevice9_SetRenderState(d, D3DRS_ZENABLE, FALSE);
        IDirect3DDevice9_SetRenderState(d, D3DRS_LIGHTING, FALSE);
        IDirect3DDevice9_SetRenderState(d, D3DRS_CULLMODE, D3DCULL_NONE);
        HRESULT dh = IDirect3DDevice9_DrawPrimitiveUP(d, D3DPT_TRIANGLESTRIP, 2, q, sizeof q[0]);
        IDirect3DDevice9_EndScene(d);
        if (FAILED(dh)) printf("show: frame %d DrawPrimitiveUP 0x%lx\n", f, dh);
        IDirect3DDevice9_Present(d, NULL, NULL, NULL, NULL);
        Sleep(10);
    }
    Sleep(200);
    GetWindowInfo(w, &wi);
    int cw = wi.rcClient.right - wi.rcClient.left, ch = wi.rcClient.bottom - wi.rcClient.top;
    printf("show: client %dx%d\n", cw, ch);
    for (int fx = 5; fx < 100; fx += 10)
        printf("show: %3d%% = %06lx\n", fx, screen_at(d, w, cw * fx / 100, ch / 2));
    ShowWindow(w, SW_HIDE);
}

static void check_anisotropy(IDirect3DDevice9 *dev, int enabled) {
    D3DCAPS9 caps = {0};
    CHECK(SUCCEEDED(IDirect3DDevice9_GetDeviceCaps(dev, &caps)), "anisotropy device caps");
    DWORD level = enabled && (caps.TextureFilterCaps & D3DPTFILTERCAPS_MINFANISOTROPIC) ?
                  (caps.MaxAnisotropy < 16 ? caps.MaxAnisotropy : 16) : 1;
    const D3DSAMPLERSTATETYPE states[] = {D3DSAMP_MINFILTER, D3DSAMP_MAGFILTER, D3DSAMP_MIPFILTER};
    for (UINT i = 0; i < sizeof states / sizeof states[0]; i++) {
        DWORD value = 0, expected = i == 0 && level >= 2 ? D3DTEXF_ANISOTROPIC : D3DTEXF_LINEAR;
        CHECK(SUCCEEDED(IDirect3DDevice9_SetSamplerState(dev, 0, states[i], D3DTEXF_LINEAR)), "set filter %d", states[i]);
        CHECK(SUCCEEDED(IDirect3DDevice9_GetSamplerState(dev, 0, states[i], &value)), "get filter %d", states[i]);
        CHECK(value == expected, "filter %d: %lu, expected %lu", states[i], value, expected);
    }
    if (level >= 2) {
        DWORD value = 0;
        CHECK(SUCCEEDED(IDirect3DDevice9_GetSamplerState(dev, 0, D3DSAMP_MAXANISOTROPY, &value)), "get max anisotropy");
        CHECK(value == level, "max anisotropy: %lu, expected %lu", value, level);
    }
    DWORD value = 0;
    CHECK(SUCCEEDED(IDirect3DDevice9_SetSamplerState(dev, 0, D3DSAMP_MINFILTER, D3DTEXF_POINT)), "set point filter");
    CHECK(SUCCEEDED(IDirect3DDevice9_GetSamplerState(dev, 0, D3DSAMP_MINFILTER, &value)) &&
          value == D3DTEXF_POINT, "point filter: %lu", value);
}

int main(int argc, char **argv) {
    if (argc < 3) { printf("usage: smoke.exe <SH3Fix.act> <plain|scaled|ws|aniso> [w h]\n"); return 2; }
    const char *mode = argv[2];
    /* As in the game: Kernel.dll's static import has loaded System32's d3d9.dll before the .act loader runs. */
    HMODULE sys = LoadLibraryA("d3d9.dll");
    if (!sys) { printf("FAIL: LoadLibrary d3d9.dll: %lu\n", GetLastError()); return 1; }
    HMODULE dll = LoadLibraryA(argv[1]);
    if (!dll) { printf("FAIL: LoadLibrary %s: %lu\n", argv[1], GetLastError()); return 1; }
    CHECK(GetProcAddress(dll, "SH3FixBuild") != NULL, "no SH3FixBuild export");
    CHECK(GetProcAddress(dll, "Direct3DCreate9") == NULL, "SH3Fix.act exports Direct3DCreate9");
    /* System32's export, hooked by the .act */
    IDirect3D9 *(WINAPI *create)(UINT) = (IDirect3D9 *(WINAPI *)(UINT))GetProcAddress(sys, "Direct3DCreate9");
    CHECK(create != NULL, "no Direct3DCreate9 in d3d9.dll");
    if (!create) return 1;

    WNDCLASSA wc = {0}; wc.lpfnWndProc = wndproc; wc.hInstance = GetModuleHandleA(NULL); wc.lpszClassName = "3D-Engine";
    RegisterClassA(&wc);
    HWND w = CreateWindowExA(0, "3D-Engine", "smoke", WS_OVERLAPPEDWINDOW, 0, 0, 800, 600, NULL, NULL, wc.hInstance, NULL);
    CHECK(w != NULL, "CreateWindowExA %lu", GetLastError());
    CHECK(GetWindowLongPtrA(w, GWLP_WNDPROC) != (LONG_PTR)wndproc, "game window not subclassed");

    UINT ew = 1920, eh = 1080;
    if (!strcmp(mode, "scaled") && argc >= 5) { ew = (UINT)atoi(argv[3]); eh = (UINT)atoi(argv[4]); }
    if (!strcmp(mode, "ws")) {   /* the DLL made the process DPI aware, so these are physical pixels */
        POINT o = {0, 0}; MONITORINFO mi = {sizeof mi};
        GetMonitorInfoA(MonitorFromPoint(o, MONITOR_DEFAULTTOPRIMARY), &mi);
        UINT mw = mi.rcMonitor.right - mi.rcMonitor.left, mh = mi.rcMonitor.bottom - mi.rcMonitor.top;
        if ((float)mw / mh > 1920.0f / 1080.0f + 0.01f) { ew = mw; eh = mh; }
        printf("monitor %ux%u\n", mw, mh);
    }

    IDirect3D9 *d3d = create(D3D_SDK_VERSION);
    CHECK(d3d != NULL, "Direct3DCreate9 returned NULL");
    if (!d3d) return 1;
    D3DPRESENT_PARAMETERS pp; game_pp(&pp, w);
    IDirect3DDevice9 *dev = NULL;
    HRESULT hr = IDirect3D9_CreateDevice(d3d, D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, w, D3DCREATE_HARDWARE_VERTEXPROCESSING, &pp, &dev);
    CHECK(SUCCEEDED(hr) && dev, "CreateDevice 0x%lx", hr);
    if (!dev) return 1;
    CHECK(pp.BackBufferWidth == 1920 && pp.BackBufferHeight == 1080, "game sees %ux%u", pp.BackBufferWidth, pp.BackBufferHeight);
    CHECK(pp.Windowed == TRUE, "not windowed");
    UINT rw, rh; bb_size(dev, &rw, &rh);
    printf("real backbuffer %ux%u (expected %ux%u)\n", rw, rh, ew, eh);
    CHECK(rw == ew && rh == eh, "real backbuffer %ux%u, expected %ux%u", rw, rh, ew, eh);
    RECT cr; GetClientRect(w, &cr);   /* from the "game exe" (this exe): the game's size */
    CHECK(cr.right == 1920 && cr.bottom == 1080, "GetClientRect from exe %ldx%ld", cr.right, cr.bottom);
    printf("device %s\n", is_ex(dev) ? "9Ex" : "plain");
    check_anisotropy(dev, !strcmp(mode, "aniso"));
    managed(dev, 1);
    frame(dev, ew, eh);
    if (getenv("SMOKE_SHOW")) show_check(dev, w, rw, rh);

    game_pp(&pp, w);
    hr = IDirect3DDevice9_Reset(dev, &pp);
    CHECK(SUCCEEDED(hr), "Reset 0x%lx", hr);
    CHECK(pp.BackBufferWidth == 1920 && pp.BackBufferHeight == 1080, "after Reset game sees %ux%u", pp.BackBufferWidth, pp.BackBufferHeight);
    bb_size(dev, &rw, &rh);
    CHECK(rw == ew && rh == eh, "after Reset real backbuffer %ux%u", rw, rh);
    check_anisotropy(dev, !strcmp(mode, "aniso"));
    managed(dev, 0);
    frame(dev, ew, eh);

    if (g_mt) IDirect3DTexture9_Release(g_mt);
    if (g_ma) IDirect3DTexture9_Release(g_ma);
    if (g_mc) IDirect3DCubeTexture9_Release(g_mc);
    if (g_mv) IDirect3DVertexBuffer9_Release(g_mv);
    if (g_mi) IDirect3DIndexBuffer9_Release(g_mi);
    IDirect3DDevice9_Release(dev);
    IDirect3D9_Release(d3d);
    DestroyWindow(w);
    printf("%s: %s\n", mode, g_fail ? "FAILED" : "ok");
    return g_fail ? 1 : 0;
}
