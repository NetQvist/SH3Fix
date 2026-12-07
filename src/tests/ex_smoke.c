// Direct3D 9Ex fact check (todos/d3d9ex-default-pool.md, Phase 0). Drives a d3d9 runtime directly (no Sh3Fix) and reports
// what it does with the things the 9Ex default-pool plan depends on: managed pool on an Ex device, locking default
// resources, default resources across Reset/ResetEx, UpdateSurface/UpdateTexture with DXT and sub-rects, CreateDevice on an
// IDirect3D9Ex, managed-only APIs, and the process address space each pool costs.
// Usage: ex_smoke.exe <path to d3d9.dll> [check|report] [mem|bufmem <n>]   (the last form is the child-process memory probe)
//   check  (default): the expected Windows-d3d9 behaviour is checked; exit 1 on a difference (run_tests.ps1 does this).
//   report: print only (for other runtimes such as DXVK; exit 0 unless the runtime can't be loaded at all).
// Every line "FACT <name>: <value>" is a result; "^ unexpected" marks a checked fact that differed.
#include <windows.h>
#include <initguid.h>
#include <d3d9.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

static int g_fail, g_check = 1;
static HWND g_wnd;
static UINT g_adapter;   /* env EX_SMOKE_ADAPTER, default 0 */
static IDirect3D9 *(WINAPI *p_create9)(UINT);
static HRESULT (WINAPI *p_create9ex)(UINT, IDirect3D9Ex **);

static const char *hrs(HRESULT hr) {
    static char b[4][16]; static int i;
    switch (hr) {
    case D3D_OK: return "D3D_OK";
    case D3DERR_INVALIDCALL: return "INVALIDCALL";
    case D3DERR_NOTAVAILABLE: return "NOTAVAILABLE";
    case D3DERR_DEVICELOST: return "DEVICELOST";
    case D3DERR_OUTOFVIDEOMEMORY: return "OUTOFVIDEOMEMORY";
    case E_OUTOFMEMORY: return "E_OUTOFMEMORY";
    case E_NOINTERFACE: return "E_NOINTERFACE";
    }
    i = (i + 1) & 3; snprintf(b[i], sizeof b[i], "0x%08lx", (unsigned long)hr); return b[i];
}
static void fact_name(const char *n) { char b[128]; snprintf(b, sizeof b, "%s:", n); printf("FACT %-53s ", b); }
#define FACT(name, ...) do { fact_name(name); printf(__VA_ARGS__); printf("\n"); } while (0)
#define EXPECT(c) do { if (!(c)) { printf("     ^ unexpected (%s)\n", #c); if (g_check) g_fail++; } } while (0)
#define HRFACT(name, hr, want) do { HRESULT _h = (hr); FACT(name, "%s", hrs(_h)); EXPECT(_h == (want)); } while (0)

static double va_used_mb(void) {
    MEMORYSTATUSEX m = {sizeof m}; GlobalMemoryStatusEx(&m);
    return (double)(m.ullTotalVirtual - m.ullAvailVirtual) / (1024.0 * 1024.0);
}

static void pp_init(D3DPRESENT_PARAMETERS *p) {
    memset(p, 0, sizeof *p);
    p->BackBufferWidth = 64; p->BackBufferHeight = 64; p->BackBufferFormat = D3DFMT_X8R8G8B8; p->BackBufferCount = 1;
    p->SwapEffect = D3DSWAPEFFECT_DISCARD; p->hDeviceWindow = g_wnd; p->Windowed = TRUE;
    p->EnableAutoDepthStencil = TRUE; p->AutoDepthStencilFormat = D3DFMT_D24S8;
    p->PresentationInterval = D3DPRESENT_INTERVAL_IMMEDIATE;
}

/* ---- drawing a texture into a small render target and reading a pixel back (verifies default-pool contents) ---- */
struct tv { float x, y, z, rhw, u, v; };
static DWORD draw_and_read(IDirect3DDevice9 *d, IDirect3DBaseTexture9 *t, int px, int py) {
    IDirect3DSurface9 *rt = NULL, *sys = NULL, *old = NULL; DWORD c = 0xdeadbeef;
    if (FAILED(IDirect3DDevice9_CreateRenderTarget(d, 16, 16, D3DFMT_X8R8G8B8, D3DMULTISAMPLE_NONE, 0, FALSE, &rt, NULL))) return c;
    IDirect3DDevice9_CreateOffscreenPlainSurface(d, 16, 16, D3DFMT_X8R8G8B8, D3DPOOL_SYSTEMMEM, &sys, NULL);
    IDirect3DDevice9_GetRenderTarget(d, 0, &old);
    IDirect3DDevice9_SetRenderTarget(d, 0, rt);
    IDirect3DDevice9_SetDepthStencilSurface(d, NULL);
    D3DVIEWPORT9 vp = {0, 0, 16, 16, 0, 1}; IDirect3DDevice9_SetViewport(d, &vp);
    IDirect3DDevice9_Clear(d, 0, NULL, D3DCLEAR_TARGET, 0xff808080, 1.0f, 0);
    IDirect3DDevice9_SetRenderState(d, D3DRS_LIGHTING, FALSE);
    IDirect3DDevice9_SetRenderState(d, D3DRS_ZENABLE, FALSE);
    IDirect3DDevice9_SetRenderState(d, D3DRS_CULLMODE, D3DCULL_NONE);
    IDirect3DDevice9_SetRenderState(d, D3DRS_ALPHABLENDENABLE, FALSE);
    IDirect3DDevice9_SetTextureStageState(d, 0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
    IDirect3DDevice9_SetTextureStageState(d, 0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
    IDirect3DDevice9_SetSamplerState(d, 0, D3DSAMP_MINFILTER, D3DTEXF_POINT);
    IDirect3DDevice9_SetSamplerState(d, 0, D3DSAMP_MAGFILTER, D3DTEXF_POINT);
    IDirect3DDevice9_SetSamplerState(d, 0, D3DSAMP_MIPFILTER, D3DTEXF_NONE);
    IDirect3DDevice9_SetTexture(d, 0, t);
    IDirect3DDevice9_SetFVF(d, D3DFVF_XYZRHW | D3DFVF_TEX1);
    struct tv q[4] = {{-0.5f, -0.5f, 0, 1, 0, 0}, {15.5f, -0.5f, 0, 1, 1, 0}, {-0.5f, 15.5f, 0, 1, 0, 1}, {15.5f, 15.5f, 0, 1, 1, 1}};
    IDirect3DDevice9_BeginScene(d);
    IDirect3DDevice9_DrawPrimitiveUP(d, D3DPT_TRIANGLESTRIP, 2, q, sizeof q[0]);
    IDirect3DDevice9_EndScene(d);
    IDirect3DDevice9_SetTexture(d, 0, NULL);
    if (sys && SUCCEEDED(IDirect3DDevice9_GetRenderTargetData(d, rt, sys))) {
        D3DLOCKED_RECT lr;
        if (SUCCEEDED(IDirect3DSurface9_LockRect(sys, &lr, NULL, D3DLOCK_READONLY))) {
            c = ((DWORD *)((BYTE *)lr.pBits + py * lr.Pitch))[px] & 0xffffff;
            IDirect3DSurface9_UnlockRect(sys);
        }
    }
    IDirect3DDevice9_SetRenderTarget(d, 0, old);
    if (old) IDirect3DSurface9_Release(old);
    if (sys) IDirect3DSurface9_Release(sys);
    IDirect3DSurface9_Release(rt);
    return c;
}
/* colour classification for DXT-decoded pixels (exact values differ by a few bits) */
static const char *colname(DWORD c) {
    int r = (c >> 16) & 255, g = (c >> 8) & 255, b = c & 255;
    if (c == 0xdeadbeef) return "unreadable";
    if (r > 0xe0 && g < 0x20 && b < 0x20) return "red";
    if (g > 0xe0 && r < 0x20 && b < 0x20) return "green";
    if (b > 0xe0 && r < 0x20 && g < 0x20) return "blue";
    if (r > 0xe0 && g > 0xe0 && b < 0x20) return "yellow";
    if (r == 0x80 && g == 0x80 && b == 0x80) return "grey(clear)";
    if (c == 0) return "black";
    return "other";
}

/* fill a lockable texture level with one colour (A8R8G8B8 or DXT1 solid blocks) */
static HRESULT fill_level(IDirect3DTexture9 *t, UINT lvl, D3DFORMAT f, DWORD argb, const RECT *r) {
    D3DLOCKED_RECT lr; D3DSURFACE_DESC sd;
    IDirect3DTexture9_GetLevelDesc(t, lvl, &sd);
    HRESULT hr = IDirect3DTexture9_LockRect(t, lvl, &lr, r, 0);
    if (FAILED(hr)) return hr;
    UINT w = r ? (UINT)(r->right - r->left) : sd.Width, h = r ? (UINT)(r->bottom - r->top) : sd.Height;
    if (f == D3DFMT_DXT1) {
        WORD c565 = (WORD)((((argb >> 19) & 31) << 11) | (((argb >> 10) & 63) << 5) | ((argb >> 3) & 31));
        UINT bw = (w + 3) / 4, bh = (h + 3) / 4;
        for (UINT y = 0; y < bh; y++)
            for (UINT x = 0; x < bw; x++) {
                WORD *blk = (WORD *)((BYTE *)lr.pBits + y * lr.Pitch + x * 8);
                blk[0] = c565; blk[1] = c565; blk[2] = 0; blk[3] = 0;
            }
    } else {
        for (UINT y = 0; y < h; y++)
            for (UINT x = 0; x < w; x++) ((DWORD *)((BYTE *)lr.pBits + y * lr.Pitch))[x] = argb;
    }
    return IDirect3DTexture9_UnlockRect(t, lvl);
}

static IDirect3DDevice9 *make_device(int ex, IDirect3D9 **out_d3d, int via_plain_create) {
    D3DPRESENT_PARAMETERS pp; pp_init(&pp);
    IDirect3DDevice9 *dev = NULL; HRESULT hr;
    *out_d3d = NULL;
    if (ex) {
        IDirect3D9Ex *d3dex = NULL;
        hr = p_create9ex(D3D_SDK_VERSION, &d3dex);
        if (FAILED(hr) || !d3dex) { printf("Direct3DCreate9Ex failed: %s\n", hrs(hr)); return NULL; }
        *out_d3d = (IDirect3D9 *)d3dex;
        if (via_plain_create) {
            hr = IDirect3D9_CreateDevice((IDirect3D9 *)d3dex, g_adapter, D3DDEVTYPE_HAL, g_wnd,
                                         D3DCREATE_HARDWARE_VERTEXPROCESSING | D3DCREATE_FPU_PRESERVE, &pp, &dev);
            FACT("IDirect3D9Ex::CreateDevice (not Ex)", "%s", hrs(hr));
        } else {
            IDirect3DDevice9Ex *dex = NULL;
            hr = IDirect3D9Ex_CreateDeviceEx(d3dex, g_adapter, D3DDEVTYPE_HAL, g_wnd,
                                             D3DCREATE_HARDWARE_VERTEXPROCESSING | D3DCREATE_FPU_PRESERVE, &pp, NULL, &dex);
            if (FAILED(hr)) printf("CreateDeviceEx failed: %s\n", hrs(hr));
            dev = (IDirect3DDevice9 *)dex;
        }
    } else {
        IDirect3D9 *d3d = p_create9(D3D_SDK_VERSION);
        if (!d3d) { printf("Direct3DCreate9 failed\n"); return NULL; }
        *out_d3d = d3d;
        hr = IDirect3D9_CreateDevice(d3d, g_adapter, D3DDEVTYPE_HAL, g_wnd,
                                     D3DCREATE_HARDWARE_VERTEXPROCESSING | D3DCREATE_FPU_PRESERVE, &pp, &dev);
        if (FAILED(hr)) printf("CreateDevice failed: %s\n", hrs(hr));
    }
    return dev;
}
static void drop_device(IDirect3DDevice9 *d, IDirect3D9 *d3d) {
    if (d) IDirect3DDevice9_Release(d);
    if (d3d) IDirect3D9_Release(d3d);
}

/* ---------------------------------------------------------------------------------------------------------------- */
static void test_pools(IDirect3DDevice9 *d) {
    printf("-- pools on the Ex device\n");
    IDirect3DTexture9 *t = NULL; IDirect3DCubeTexture9 *ct = NULL; IDirect3DVolumeTexture9 *vt = NULL;
    IDirect3DVertexBuffer9 *vb = NULL; IDirect3DIndexBuffer9 *ib = NULL;
    HRFACT("CreateTexture MANAGED", IDirect3DDevice9_CreateTexture(d, 16, 16, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &t, NULL), D3DERR_INVALIDCALL);
    if (t) { IDirect3DTexture9_Release(t); t = NULL; }
    HRFACT("CreateCubeTexture MANAGED", IDirect3DDevice9_CreateCubeTexture(d, 16, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &ct, NULL), D3DERR_INVALIDCALL);
    if (ct) { IDirect3DCubeTexture9_Release(ct); ct = NULL; }
    HRFACT("CreateVolumeTexture MANAGED", IDirect3DDevice9_CreateVolumeTexture(d, 16, 16, 4, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &vt, NULL), D3DERR_INVALIDCALL);
    if (vt) { IDirect3DVolumeTexture9_Release(vt); vt = NULL; }
    HRFACT("CreateVertexBuffer MANAGED", IDirect3DDevice9_CreateVertexBuffer(d, 4096, 0, 0, D3DPOOL_MANAGED, &vb, NULL), D3DERR_INVALIDCALL);
    if (vb) { IDirect3DVertexBuffer9_Release(vb); vb = NULL; }
    HRFACT("CreateIndexBuffer MANAGED", IDirect3DDevice9_CreateIndexBuffer(d, 4096, 0, D3DFMT_INDEX16, D3DPOOL_MANAGED, &ib, NULL), D3DERR_INVALIDCALL);
    if (ib) { IDirect3DIndexBuffer9_Release(ib); ib = NULL; }
    HRFACT("CreateTexture SYSTEMMEM", IDirect3DDevice9_CreateTexture(d, 16, 16, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_SYSTEMMEM, &t, NULL), D3D_OK);
    if (t) {   /* can a SYSTEMMEM texture be drawn from on Ex? (it can't on a plain device) */
        fill_level(t, 0, D3DFMT_A8R8G8B8, 0xff00ff00, NULL);
        DWORD c = draw_and_read(d, (IDirect3DBaseTexture9 *)t, 8, 8);
        FACT("draw from a SYSTEMMEM texture", "%s (0x%06lx)", colname(c), c);
        IDirect3DTexture9_Release(t); t = NULL;
    }
}

static void test_locks(IDirect3DDevice9 *d) {
    printf("-- locking default-pool resources\n");
    IDirect3DTexture9 *t = NULL; IDirect3DSurface9 *s = NULL; D3DLOCKED_RECT lr; HRESULT hr;
    hr = IDirect3DDevice9_CreateTexture(d, 16, 16, 0, 0, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &t, NULL);
    FACT("CreateTexture DEFAULT static A8R8G8B8", "%s", hrs(hr));
    if (t) {
        hr = IDirect3DTexture9_LockRect(t, 0, &lr, NULL, 0);
        HRFACT("  LockRect level 0", hr, D3DERR_INVALIDCALL);
        if (SUCCEEDED(hr)) IDirect3DTexture9_UnlockRect(t, 0);
        hr = IDirect3DTexture9_LockRect(t, 1, &lr, NULL, D3DLOCK_READONLY);
        HRFACT("  LockRect level 1 READONLY", hr, D3DERR_INVALIDCALL);
        if (SUCCEEDED(hr)) IDirect3DTexture9_UnlockRect(t, 1);
        if (SUCCEEDED(IDirect3DTexture9_GetSurfaceLevel(t, 0, &s))) {
            hr = IDirect3DSurface9_LockRect(s, &lr, NULL, 0);
            HRFACT("  GetSurfaceLevel(0)->LockRect", hr, D3DERR_INVALIDCALL);
            if (SUCCEEDED(hr)) IDirect3DSurface9_UnlockRect(s);
            IDirect3DSurface9_Release(s); s = NULL;
        }
        FACT("  SetLOD(1) returns", "%lu (previous LOD; 0 = no-op for non-managed)", IDirect3DTexture9_SetLOD(t, 1));
        FACT("  SetPriority(5) returns", "%lu", IDirect3DTexture9_SetPriority(t, 5));
        IDirect3DTexture9_PreLoad(t);
        HRFACT("  AddDirtyRect(NULL)", IDirect3DTexture9_AddDirtyRect(t, NULL), D3D_OK);
        IDirect3DTexture9_Release(t); t = NULL;
    }
    /* dynamic textures: lockable; do reads see what was written (D3DX filters read the previous level)? */
    hr = IDirect3DDevice9_CreateTexture(d, 16, 16, 0, D3DUSAGE_DYNAMIC, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &t, NULL);
    FACT("CreateTexture DEFAULT DYNAMIC A8R8G8B8 (full chain)", "%s", hrs(hr));
    if (t) {
        FACT("  levels", "%lu", IDirect3DTexture9_GetLevelCount(t));
        HRFACT("  LockRect level 0 (flags 0), fill", fill_level(t, 0, D3DFMT_A8R8G8B8, 0xff0000ff, NULL), D3D_OK);
        HRFACT("  LockRect level 2 (flags 0), fill", fill_level(t, 2, D3DFMT_A8R8G8B8, 0xffff0000, NULL), D3D_OK);
        hr = IDirect3DTexture9_LockRect(t, 0, &lr, NULL, D3DLOCK_READONLY);
        HRFACT("  LockRect level 0 READONLY", hr, D3D_OK);
        if (SUCCEEDED(hr)) {
            DWORD v = ((DWORD *)lr.pBits)[5];
            FACT("  read back level 0", "0x%08lx (wrote 0xff0000ff)", v); EXPECT(v == 0xff0000ff);
            IDirect3DTexture9_UnlockRect(t, 0);
        }
        RECT sub = {4, 4, 8, 8};
        HRFACT("  LockRect level 0 sub-rect", fill_level(t, 0, D3DFMT_A8R8G8B8, 0xff00ff00, &sub), D3D_OK);
        DWORD c = draw_and_read(d, (IDirect3DBaseTexture9 *)t, 5, 5), c2 = draw_and_read(d, (IDirect3DBaseTexture9 *)t, 1, 1);
        FACT("  drawn: sub-rect / outside", "%s / %s", colname(c), colname(c2)); EXPECT(c == 0x00ff00 && c2 == 0x0000ff);
        hr = IDirect3DTexture9_LockRect(t, 0, &lr, NULL, D3DLOCK_DISCARD);
        HRFACT("  LockRect level 0 DISCARD", hr, D3D_OK);
        if (SUCCEEDED(hr)) IDirect3DTexture9_UnlockRect(t, 0);
        if (SUCCEEDED(IDirect3DTexture9_GetSurfaceLevel(t, 1, &s))) {
            hr = IDirect3DSurface9_LockRect(s, &lr, NULL, 0);
            HRFACT("  GetSurfaceLevel(1)->LockRect", hr, D3D_OK);
            if (SUCCEEDED(hr)) IDirect3DSurface9_UnlockRect(s);
            IDirect3DSurface9_Release(s); s = NULL;
        }
        IDirect3DTexture9_Release(t); t = NULL;
    }
    hr = IDirect3DDevice9_CreateTexture(d, 16, 16, 0, D3DUSAGE_DYNAMIC, D3DFMT_DXT1, D3DPOOL_DEFAULT, &t, NULL);
    FACT("CreateTexture DEFAULT DYNAMIC DXT1", "%s", hrs(hr));
    if (t) {
        HRFACT("  LockRect + fill red", fill_level(t, 0, D3DFMT_DXT1, 0xffff0000, NULL), D3D_OK);
        DWORD c = draw_and_read(d, (IDirect3DBaseTexture9 *)t, 8, 8);
        FACT("  drawn", "%s (0x%06lx)", colname(c), c);
        IDirect3DTexture9_Release(t); t = NULL;
    }
    IDirect3DCubeTexture9 *ct = NULL;
    if (SUCCEEDED(IDirect3DDevice9_CreateCubeTexture(d, 16, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &ct, NULL))) {
        hr = IDirect3DCubeTexture9_LockRect(ct, D3DCUBEMAP_FACE_POSITIVE_X, 0, &lr, NULL, 0);
        HRFACT("Cube DEFAULT static LockRect", hr, D3DERR_INVALIDCALL);
        if (SUCCEEDED(hr)) IDirect3DCubeTexture9_UnlockRect(ct, D3DCUBEMAP_FACE_POSITIVE_X, 0);
        IDirect3DCubeTexture9_Release(ct);
    }
    IDirect3DVolumeTexture9 *vt = NULL; D3DLOCKED_BOX lb;
    if (SUCCEEDED(IDirect3DDevice9_CreateVolumeTexture(d, 16, 16, 4, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &vt, NULL))) {
        hr = IDirect3DVolumeTexture9_LockBox(vt, 0, &lb, NULL, 0);
        HRFACT("Volume DEFAULT static LockBox", hr, D3DERR_INVALIDCALL);
        if (SUCCEEDED(hr)) IDirect3DVolumeTexture9_UnlockBox(vt, 0);
        IDirect3DVolumeTexture9_Release(vt);
    }

    /* buffers */
    static const struct { DWORD usage; const char *name; } bu[] = {
        {0, "VB DEFAULT usage 0"}, {D3DUSAGE_WRITEONLY, "VB DEFAULT WRITEONLY"}, {D3DUSAGE_DYNAMIC | D3DUSAGE_WRITEONLY, "VB DEFAULT DYNAMIC|WRITEONLY"},
        {D3DUSAGE_DYNAMIC, "VB DEFAULT DYNAMIC"}};
    for (int i = 0; i < 4; i++) {
        IDirect3DVertexBuffer9 *vb = NULL; void *p; char n[96];
        hr = IDirect3DDevice9_CreateVertexBuffer(d, 4096, bu[i].usage, 0, D3DPOOL_DEFAULT, &vb, NULL);
        if (FAILED(hr)) { FACT(bu[i].name, "create %s", hrs(hr)); continue; }
        DWORD lf = (bu[i].usage & D3DUSAGE_DYNAMIC) ? D3DLOCK_DISCARD : 0;
        hr = IDirect3DVertexBuffer9_Lock(vb, 0, 0, &p, lf);
        snprintf(n, sizeof n, "%s Lock", bu[i].name); HRFACT(n, hr, D3D_OK);
        if (SUCCEEDED(hr)) { for (int k = 0; k < 1024; k++) ((DWORD *)p)[k] = 0x12340000u + k; IDirect3DVertexBuffer9_Unlock(vb); }
        hr = IDirect3DVertexBuffer9_Lock(vb, 256, 64, &p, D3DLOCK_READONLY);
        snprintf(n, sizeof n, "%s Lock READONLY", bu[i].name);
        if (SUCCEEDED(hr)) {
            DWORD v = ((DWORD *)p)[0];
            FACT(n, "%s, read 0x%08lx (wrote 0x12340040)%s", hrs(hr), v, v == 0x12340040u ? " = same" : " = DIFFERENT");
            if (bu[i].usage == 0) EXPECT(v == 0x12340040u);
            IDirect3DVertexBuffer9_Unlock(vb);
        } else FACT(n, "%s", hrs(hr));
        if (!(bu[i].usage & D3DUSAGE_DYNAMIC)) {   /* partial re-lock with offset, as a sub-range update */
            hr = IDirect3DVertexBuffer9_Lock(vb, 1024, 512, &p, 0);
            snprintf(n, sizeof n, "%s Lock(1024,512)", bu[i].name); HRFACT(n, hr, D3D_OK);
            if (SUCCEEDED(hr)) IDirect3DVertexBuffer9_Unlock(vb);
        }
        IDirect3DVertexBuffer9_Release(vb);
    }
    IDirect3DIndexBuffer9 *ib = NULL; void *p;
    if (SUCCEEDED(IDirect3DDevice9_CreateIndexBuffer(d, 4096, 0, D3DFMT_INDEX16, D3DPOOL_DEFAULT, &ib, NULL))) {
        hr = IDirect3DIndexBuffer9_Lock(ib, 0, 0, &p, 0);
        HRFACT("IB DEFAULT usage 0 Lock", hr, D3D_OK);
        if (SUCCEEDED(hr)) { ((WORD *)p)[7] = 0xbeef; IDirect3DIndexBuffer9_Unlock(ib); }
        hr = IDirect3DIndexBuffer9_Lock(ib, 0, 0, &p, D3DLOCK_READONLY);
        if (SUCCEEDED(hr)) { FACT("IB DEFAULT usage 0 read back", "0x%04x", ((WORD *)p)[7]); EXPECT(((WORD *)p)[7] == 0xbeef); IDirect3DIndexBuffer9_Unlock(ib); }
        IDirect3DIndexBuffer9_Release(ib);
    }
}

static void test_update(IDirect3DDevice9 *d) {
    printf("-- UpdateSurface / UpdateTexture into static default textures\n");
    IDirect3DTexture9 *src = NULL, *dst = NULL; IDirect3DSurface9 *ss = NULL, *ds = NULL;
    /* DXT1 16x16 with full chain (16, 8, 4, 2, 1) */
    IDirect3DDevice9_CreateTexture(d, 16, 16, 0, 0, D3DFMT_DXT1, D3DPOOL_SYSTEMMEM, &src, NULL);
    IDirect3DDevice9_CreateTexture(d, 16, 16, 0, 0, D3DFMT_DXT1, D3DPOOL_DEFAULT, &dst, NULL);
    if (!src || !dst) { FACT("DXT1 textures", "could not create"); g_fail += g_check; goto out; }
    fill_level(src, 0, D3DFMT_DXT1, 0xffff0000, NULL);
    IDirect3DTexture9_GetSurfaceLevel(src, 0, &ss); IDirect3DTexture9_GetSurfaceLevel(dst, 0, &ds);
    HRFACT("DXT1 UpdateSurface whole level", IDirect3DDevice9_UpdateSurface(d, ss, NULL, ds, NULL), D3D_OK);
    FACT("  drawn", "%s", colname(draw_and_read(d, (IDirect3DBaseTexture9 *)dst, 8, 8)));
    EXPECT(!strcmp(colname(draw_and_read(d, (IDirect3DBaseTexture9 *)dst, 8, 8)), "red"));
    fill_level(src, 0, D3DFMT_DXT1, 0xff00ff00, NULL);
    { RECT r = {4, 4, 8, 8}; POINT pt = {4, 4};
      HRFACT("DXT1 UpdateSurface block-aligned sub-rect (4,4)-(8,8)", IDirect3DDevice9_UpdateSurface(d, ss, &r, ds, &pt), D3D_OK);
      const char *in = colname(draw_and_read(d, (IDirect3DBaseTexture9 *)dst, 5, 5)), *outc = colname(draw_and_read(d, (IDirect3DBaseTexture9 *)dst, 12, 12));
      FACT("  drawn inside / outside", "%s / %s", in, outc); EXPECT(!strcmp(in, "green") && !strcmp(outc, "red")); }
    { RECT r = {1, 1, 5, 5}; POINT pt = {1, 1};
      HRFACT("DXT1 UpdateSurface unaligned rect (1,1)-(5,5)", IDirect3DDevice9_UpdateSurface(d, ss, &r, ds, &pt), D3DERR_INVALIDCALL); }
    { RECT r = {0, 0, 4, 4}; POINT pt = {2, 2};
      HRFACT("DXT1 UpdateSurface aligned rect, unaligned dest point", IDirect3DDevice9_UpdateSurface(d, ss, &r, ds, &pt), D3DERR_INVALIDCALL); }
    { RECT r = {8, 8, 16, 16}; POINT pt = {0, 0};
      HRFACT("DXT1 UpdateSurface rect to another position", IDirect3DDevice9_UpdateSurface(d, ss, &r, ds, &pt), D3D_OK); }
    IDirect3DSurface9_Release(ss); IDirect3DSurface9_Release(ds); ss = ds = NULL;
    /* 2x2 and 1x1 levels of a DXT texture (smaller than one block) */
    IDirect3DTexture9_GetSurfaceLevel(src, 3, &ss); IDirect3DTexture9_GetSurfaceLevel(dst, 3, &ds);
    HRFACT("DXT1 UpdateSurface 2x2 level, NULL rect", IDirect3DDevice9_UpdateSurface(d, ss, NULL, ds, NULL), D3D_OK);
    { RECT r = {0, 0, 2, 2}; POINT pt = {0, 0};
      HRFACT("DXT1 UpdateSurface 2x2 level, rect (0,0)-(2,2)", IDirect3DDevice9_UpdateSurface(d, ss, &r, ds, &pt), D3D_OK); }
    IDirect3DSurface9_Release(ss); IDirect3DSurface9_Release(ds); ss = ds = NULL;
    for (UINT l = 0; l < IDirect3DTexture9_GetLevelCount(src); l++) fill_level(src, l, D3DFMT_DXT1, 0xff0000ff, NULL);
    HRFACT("DXT1 UpdateTexture whole chain", IDirect3DDevice9_UpdateTexture(d, (IDirect3DBaseTexture9 *)src, (IDirect3DBaseTexture9 *)dst), D3D_OK);
    FACT("  drawn", "%s", colname(draw_and_read(d, (IDirect3DBaseTexture9 *)dst, 8, 8)));
    /* UpdateTexture uploads only dirty regions of the source: a source locked with a sub-rect marks just that rect */
    { RECT r = {0, 0, 4, 4};
      fill_level(src, 0, D3DFMT_DXT1, 0xffff0000, &r);
      IDirect3DDevice9_UpdateTexture(d, (IDirect3DBaseTexture9 *)src, (IDirect3DBaseTexture9 *)dst);
      const char *a = colname(draw_and_read(d, (IDirect3DBaseTexture9 *)dst, 1, 1)), *b = colname(draw_and_read(d, (IDirect3DBaseTexture9 *)dst, 12, 12));
      FACT("UpdateTexture after sub-rect lock: dirty / rest", "%s / %s", a, b); }
    /* UpdateTexture with a source that has fewer levels than the destination */
    {
        IDirect3DTexture9 *s1 = NULL;
        if (SUCCEEDED(IDirect3DDevice9_CreateTexture(d, 16, 16, 1, 0, D3DFMT_DXT1, D3DPOOL_SYSTEMMEM, &s1, NULL))) {
            FACT("UpdateTexture 1-level src into 5-level dst", "%s", hrs(IDirect3DDevice9_UpdateTexture(d, (IDirect3DBaseTexture9 *)s1, (IDirect3DBaseTexture9 *)dst)));
            IDirect3DTexture9_Release(s1);
        }
    }
    /* A8R8G8B8: unaligned sub-rects are fine */
    IDirect3DTexture9_Release(src); IDirect3DTexture9_Release(dst); src = dst = NULL;
    IDirect3DDevice9_CreateTexture(d, 16, 16, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_SYSTEMMEM, &src, NULL);
    IDirect3DDevice9_CreateTexture(d, 16, 16, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &dst, NULL);
    if (src && dst) {
        fill_level(src, 0, D3DFMT_A8R8G8B8, 0xffffff00, NULL);
        IDirect3DTexture9_GetSurfaceLevel(src, 0, &ss); IDirect3DTexture9_GetSurfaceLevel(dst, 0, &ds);
        RECT r = {3, 3, 7, 6}; POINT pt = {3, 3};
        HRFACT("A8R8G8B8 UpdateSurface unaligned sub-rect", IDirect3DDevice9_UpdateSurface(d, ss, &r, ds, &pt), D3D_OK);
        FACT("  drawn", "%s", colname(draw_and_read(d, (IDirect3DBaseTexture9 *)dst, 4, 4)));
        IDirect3DSurface9_Release(ss); IDirect3DSurface9_Release(ds); ss = ds = NULL;
    }
out:
    if (src) IDirect3DTexture9_Release(src);
    if (dst) IDirect3DTexture9_Release(dst);
}

/* default resources across Reset / ResetEx without releasing them */
static void test_reset(IDirect3DDevice9 *d, int ex) {
    printf("-- default resources across Reset (%s device)\n", ex ? "Ex" : "plain");
    IDirect3DTexture9 *tex = NULL, *src = NULL, *rtt = NULL; IDirect3DVertexBuffer9 *vb = NULL; IDirect3DSurface9 *rts = NULL;
    IDirect3DSurface9 *ss = NULL, *ds = NULL; HRESULT hr;
    IDirect3DDevice9_CreateTexture(d, 16, 16, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_SYSTEMMEM, &src, NULL);
    IDirect3DDevice9_CreateTexture(d, 16, 16, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &tex, NULL);
    IDirect3DDevice9_CreateTexture(d, 16, 16, 1, D3DUSAGE_RENDERTARGET, D3DFMT_X8R8G8B8, D3DPOOL_DEFAULT, &rtt, NULL);
    IDirect3DDevice9_CreateVertexBuffer(d, 4096, 0, 0, D3DPOOL_DEFAULT, &vb, NULL);
    if (!src || !tex || !rtt || !vb) { FACT("reset resources", "could not create"); g_fail += g_check; goto out; }
    fill_level(src, 0, D3DFMT_A8R8G8B8, 0xff0000ff, NULL);
    IDirect3DTexture9_GetSurfaceLevel(src, 0, &ss); IDirect3DTexture9_GetSurfaceLevel(tex, 0, &ds);
    IDirect3DDevice9_UpdateSurface(d, ss, NULL, ds, NULL);
    IDirect3DSurface9_Release(ss); IDirect3DSurface9_Release(ds);
    IDirect3DTexture9_GetSurfaceLevel(rtt, 0, &rts);
    IDirect3DDevice9_ColorFill(d, rts, NULL, 0xffffff00);
    void *p; if (SUCCEEDED(IDirect3DVertexBuffer9_Lock(vb, 0, 0, &p, 0))) { ((DWORD *)p)[3] = 0xcafef00d; IDirect3DVertexBuffer9_Unlock(vb); }

    D3DPRESENT_PARAMETERS pp; pp_init(&pp); pp.BackBufferWidth = 96; pp.BackBufferHeight = 80;
    hr = IDirect3DDevice9_Reset(d, &pp);
    FACT(ex ? "Ex: Reset with DEFAULT texture/RT/VB alive" : "plain: Reset with DEFAULT texture/RT/VB alive", "%s", hrs(hr));
    EXPECT(ex ? hr == D3D_OK : hr == D3DERR_INVALIDCALL);
    if (ex && SUCCEEDED(hr)) {
        const char *c = colname(draw_and_read(d, (IDirect3DBaseTexture9 *)tex, 8, 8));
        FACT("  static DEFAULT texture after Reset", "%s", c); EXPECT(!strcmp(c, "blue"));
        c = colname(draw_and_read(d, (IDirect3DBaseTexture9 *)rtt, 8, 8));
        FACT("  render-target texture after Reset", "%s", c); EXPECT(!strcmp(c, "yellow"));
        if (SUCCEEDED(IDirect3DVertexBuffer9_Lock(vb, 0, 0, &p, D3DLOCK_READONLY))) {
            FACT("  DEFAULT VB after Reset", "0x%08lx", ((DWORD *)p)[3]); EXPECT(((DWORD *)p)[3] == 0xcafef00du);
            IDirect3DVertexBuffer9_Unlock(vb);
        }
        pp_init(&pp);
        hr = IDirect3DDevice9Ex_ResetEx((IDirect3DDevice9Ex *)d, &pp, NULL);
        HRFACT("Ex: ResetEx with them alive", hr, D3D_OK);
        c = colname(draw_and_read(d, (IDirect3DBaseTexture9 *)tex, 8, 8));
        FACT("  static DEFAULT texture after ResetEx", "%s", c); EXPECT(!strcmp(c, "blue"));
        c = colname(draw_and_read(d, (IDirect3DBaseTexture9 *)rtt, 8, 8));
        FACT("  render-target texture after ResetEx", "%s", c); EXPECT(!strcmp(c, "yellow"));
        IDirect3DSurface9 *bb = NULL;   /* the backbuffer object itself is recreated by Reset */
        IDirect3DDevice9_GetBackBuffer(d, 0, 0, D3DBACKBUFFER_TYPE_MONO, &bb);
        if (bb) { D3DSURFACE_DESC sd; IDirect3DSurface9_GetDesc(bb, &sd); FACT("  backbuffer after ResetEx", "%ux%u", sd.Width, sd.Height); IDirect3DSurface9_Release(bb); }
        HRFACT("  TestCooperativeLevel", IDirect3DDevice9_TestCooperativeLevel(d), D3D_OK);
        FACT("  CheckDeviceState(window)", "%s", hrs(IDirect3DDevice9Ex_CheckDeviceState((IDirect3DDevice9Ex *)d, g_wnd)));
        HRFACT("  EvictManagedResources", IDirect3DDevice9_EvictManagedResources(d), D3D_OK);
        FACT("  GetAvailableTextureMem", "%u MB", IDirect3DDevice9_GetAvailableTextureMem(d) >> 20);
    }
out:
    if (rts) IDirect3DSurface9_Release(rts);
    if (rtt) IDirect3DTexture9_Release(rtt);
    if (tex) IDirect3DTexture9_Release(tex);
    if (src) IDirect3DTexture9_Release(src);
    if (vb) IDirect3DVertexBuffer9_Release(vb);
}

/* process address space taken by 128 MB of textures and 64 MB of vertex buffers in each pool */
static void test_memory(int only) {
    if (only <= 0) printf("-- address space per pool (128 MB of A8R8G8B8 textures, 64 MB of vertex buffers)\n");
    enum { NT = 32, NB = 64 };
    static const struct { int ex; D3DPOOL pool; DWORD usage; const char *name; } cfg[] = {
        {0, D3DPOOL_MANAGED, 0, "plain device, MANAGED"},
        {1, D3DPOOL_DEFAULT, 0, "Ex device, DEFAULT static (UpdateTexture)"},
        {1, D3DPOOL_DEFAULT, D3DUSAGE_DYNAMIC, "Ex device, DEFAULT DYNAMIC (LockRect)"},
        {1, D3DPOOL_DEFAULT, 0, "Ex device, DEFAULT static, temp SYSTEMMEM each"},
    };
    for (int c = 0; c < 4; c++) {
        if (only >= 0 && c != only) continue;
        IDirect3D9 *d3d; IDirect3DDevice9 *d = make_device(cfg[c].ex, &d3d, 0);
        if (!d) { drop_device(d, d3d); continue; }
        IDirect3DTexture9 *t[NT] = {0}, *src = NULL; IDirect3DVertexBuffer9 *vb[NB] = {0};
        if (c == 1) {
            IDirect3DDevice9_CreateTexture(d, 1024, 1024, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_SYSTEMMEM, &src, NULL);
            if (src) fill_level(src, 0, D3DFMT_A8R8G8B8, 0xff336699, NULL);
        }
        double before = va_used_mb();
        int made = 0;
        for (int i = 0; i < NT; i++) {
            if (FAILED(IDirect3DDevice9_CreateTexture(d, 1024, 1024, 1, cfg[c].usage, D3DFMT_A8R8G8B8, cfg[c].pool, &t[i], NULL))) continue;
            made++;
            if (c == 3) {   /* Phase 3 scheme: a temporary SYSTEMMEM shadow per texture, released after the upload */
                IDirect3DTexture9 *tmp = NULL;
                if (SUCCEEDED(IDirect3DDevice9_CreateTexture(d, 1024, 1024, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_SYSTEMMEM, &tmp, NULL))) {
                    fill_level(tmp, 0, D3DFMT_A8R8G8B8, 0xff336699, NULL);
                    IDirect3DDevice9_UpdateTexture(d, (IDirect3DBaseTexture9 *)tmp, (IDirect3DBaseTexture9 *)t[i]);
                    IDirect3DTexture9_Release(tmp);
                }
            } else if (src) {
                /* dirty the whole source again so UpdateTexture copies it every time */
                IDirect3DTexture9_AddDirtyRect(src, NULL);
                IDirect3DDevice9_UpdateTexture(d, (IDirect3DBaseTexture9 *)src, (IDirect3DBaseTexture9 *)t[i]);
            } else fill_level(t[i], 0, D3DFMT_A8R8G8B8, 0xff336699, NULL);
            IDirect3DDevice9_SetTexture(d, 0, (IDirect3DBaseTexture9 *)t[i]);
            IDirect3DTexture9_PreLoad(t[i]);
        }
        IDirect3DDevice9_SetTexture(d, 0, NULL);
        draw_and_read(d, (IDirect3DBaseTexture9 *)t[0], 0, 0);   /* flush */
        double mid = va_used_mb();
        DWORD vbusage = cfg[c].usage ? (D3DUSAGE_DYNAMIC | D3DUSAGE_WRITEONLY) : (cfg[c].pool == D3DPOOL_DEFAULT ? D3DUSAGE_WRITEONLY : 0);
        int vmade = 0;
        for (int i = 0; i < NB; i++) {
            void *p;
            if (FAILED(IDirect3DDevice9_CreateVertexBuffer(d, 1 << 20, vbusage, 0, cfg[c].pool, &vb[i], NULL))) continue;
            vmade++;
            if (SUCCEEDED(IDirect3DVertexBuffer9_Lock(vb[i], 0, 0, &p, cfg[c].usage ? D3DLOCK_DISCARD : 0))) {
                memset(p, 0x5a, 1 << 20); IDirect3DVertexBuffer9_Unlock(vb[i]);
            }
        }
        draw_and_read(d, (IDirect3DBaseTexture9 *)t[0], 0, 0);
        double after = va_used_mb();
        printf("FACT %-53s textures %d: +%.0f MB, VBs %d (WRITEONLY=%d): +%.0f MB\n", cfg[c].name, made, mid - before,
               vmade, (vbusage & D3DUSAGE_WRITEONLY) != 0, after - mid);
        for (int i = 0; i < NB; i++) if (vb[i]) IDirect3DVertexBuffer9_Release(vb[i]);
        for (int i = 0; i < NT; i++) if (t[i]) IDirect3DTexture9_Release(t[i]);
        if (src) IDirect3DTexture9_Release(src);
        drop_device(d, d3d);
    }
}

/* where default-pool buffer address space comes from: 64 MB of vertex buffers on the Ex device, measured after create,
   after Lock+fill+Unlock, and after drawing from them; different sizes, usages and lock flags */
static void test_bufmem(int only) {
    if (only <= 0) printf("-- address space of DEFAULT vertex buffers by stage (64 MB total)\n");
    static const struct { DWORD size, usage, lockflags; const char *name; int total_mb, reuse, managed, locksize, after; } cfg[] = {
        {1 << 20, D3DUSAGE_WRITEONLY, 0, "1 MB WRITEONLY, Lock 0"},
        {1 << 20, 0, 0, "1 MB usage 0, Lock 0"},
        {1 << 20, D3DUSAGE_WRITEONLY, D3DLOCK_DISCARD, "1 MB WRITEONLY, Lock DISCARD"},
        {1 << 20, D3DUSAGE_WRITEONLY, D3DLOCK_NOOVERWRITE, "1 MB WRITEONLY, Lock NOOVERWRITE"},
        {40 << 10, D3DUSAGE_WRITEONLY, 0, "40 KB WRITEONLY, Lock 0"},
        {1 << 20, D3DUSAGE_DYNAMIC | D3DUSAGE_WRITEONLY, D3DLOCK_DISCARD, "1 MB DYNAMIC|WRITEONLY, DISCARD"},
        {40 << 10, D3DUSAGE_WRITEONLY, 0, "40 KB WRITEONLY, Lock 0, 256 MB", 256},
        {1 << 20, D3DUSAGE_WRITEONLY, 0, "1 MB WRITEONLY, 2nd round after release", 64, 1},
        {1 << 20, 0, 0, "plain device: 1 MB MANAGED, Lock 0", 64, 0, 1},
        /* Phase 4 probes: does the mapping follow the locked range, and can anything drop it afterwards? */
        {1 << 20, D3DUSAGE_WRITEONLY, 0, "1 MB WRITEONLY, only the first 64 KB locked", 64, 0, 0, 64 << 10},
        {1 << 20, D3DUSAGE_WRITEONLY, 0, "1 MB WRITEONLY, 16 locks of 64 KB each", 64, 0, 0, -(64 << 10)},
        {1 << 20, D3DUSAGE_WRITEONLY, 0, "1 MB WRITEONLY, then ResetEx", 64, 0, 0, 0, 1},
        {1 << 20, D3DUSAGE_WRITEONLY, 0, "1 MB WRITEONLY, then EvictManagedResources", 64, 0, 0, 0, 2},
    };
    for (int c = 0; c < (int)(sizeof cfg / sizeof cfg[0]); c++) {
        if (only >= 0 && c != only) continue;
        IDirect3D9 *d3d; IDirect3DDevice9 *d = make_device(!cfg[c].managed, &d3d, 0);
        D3DPOOL pool = cfg[c].managed ? D3DPOOL_MANAGED : D3DPOOL_DEFAULT;
        if (!d) { drop_device(d, d3d); continue; }
        int n = ((cfg[c].total_mb ? cfg[c].total_mb : 64) << 20) / cfg[c].size;
        IDirect3DVertexBuffer9 **vb = calloc(n, sizeof *vb);
        if (cfg[c].reuse) {   /* a first round, released: does the second reuse its address space? */
            for (int i = 0; i < n; i++) {
                void *p;
                IDirect3DDevice9_CreateVertexBuffer(d, cfg[c].size, cfg[c].usage, D3DFVF_XYZRHW, pool, &vb[i], NULL);
                if (vb[i] && SUCCEEDED(IDirect3DVertexBuffer9_Lock(vb[i], 0, 0, &p, 0))) { memset(p, 0, cfg[c].size); IDirect3DVertexBuffer9_Unlock(vb[i]); }
            }
            for (int i = 0; i < n; i++) if (vb[i]) { IDirect3DVertexBuffer9_Release(vb[i]); vb[i] = NULL; }
            IDirect3DDevice9_Present(d, NULL, NULL, NULL, NULL);
            Sleep(300);
        }
        double v0 = va_used_mb();
        for (int i = 0; i < n; i++) IDirect3DDevice9_CreateVertexBuffer(d, cfg[c].size, cfg[c].usage, D3DFVF_XYZRHW, pool, &vb[i], NULL);
        double v1 = va_used_mb();
        for (int i = 0; i < n; i++) {
            void *p;
            int ls = cfg[c].locksize;
            if (ls < 0) {   /* the whole buffer in chunks of -ls */
                for (DWORD o = 0; vb[i] && o < cfg[c].size; o += (DWORD)-ls)
                    if (SUCCEEDED(IDirect3DVertexBuffer9_Lock(vb[i], o, (UINT)-ls, &p, cfg[c].lockflags))) { memset(p, 0, (size_t)-ls); IDirect3DVertexBuffer9_Unlock(vb[i]); }
            } else if (vb[i] && SUCCEEDED(IDirect3DVertexBuffer9_Lock(vb[i], 0, ls ? (UINT)ls : 0, &p, cfg[c].lockflags))) {
                memset(p, 0, ls ? (size_t)ls : cfg[c].size); IDirect3DVertexBuffer9_Unlock(vb[i]);
            }
        }
        double v2 = va_used_mb();
        if (cfg[c].after) {
            if (cfg[c].after == 1) {
                D3DPRESENT_PARAMETERS pp; pp_init(&pp);
                HRESULT r = IDirect3DDevice9Ex_ResetEx((IDirect3DDevice9Ex *)d, &pp, NULL);
                if (FAILED(r)) printf("ResetEx %s\n", hrs(r));
            } else IDirect3DDevice9_EvictManagedResources(d);
            Sleep(300);
            double va = va_used_mb();
            printf("FACT %-53s after the fill: %+.0f MB\n", cfg[c].name, va - v2);
            v2 = va;
        }
        IDirect3DDevice9_SetFVF(d, D3DFVF_XYZRHW);
        IDirect3DDevice9_BeginScene(d);
        for (int i = 0; i < n; i++)
            if (vb[i]) { IDirect3DDevice9_SetStreamSource(d, 0, vb[i], 0, 16); IDirect3DDevice9_DrawPrimitive(d, D3DPT_TRIANGLELIST, 0, 1); }
        IDirect3DDevice9_EndScene(d);
        IDirect3DDevice9_SetStreamSource(d, 0, NULL, 0, 0);
        IDirect3DDevice9_Present(d, NULL, NULL, NULL, NULL);
        IDirect3DDevice9_Present(d, NULL, NULL, NULL, NULL);
        Sleep(100);
        double v3 = va_used_mb();
        for (int i = 0; i < n; i++) if (vb[i]) IDirect3DVertexBuffer9_Release(vb[i]);
        IDirect3DDevice9_Present(d, NULL, NULL, NULL, NULL);
        Sleep(300);
        double v4 = va_used_mb();
        free(vb);
        drop_device(d, d3d);
        Sleep(300);
        double v5 = va_used_mb();
        printf("FACT %-53s %d buffers: create %+.0f, lock/fill %+.0f, draw %+.0f, release %+.0f, device gone %+.0f MB\n", cfg[c].name, n,
               v1 - v0, v2 - v1, v3 - v2, v4 - v3, v5 - v4);
    }
}

/* ---- shared buffers filled by another process (todos/d3d9ex-default-pool.md Phase 4) ----
   Parent: creates static DEFAULT vertex/index buffers with shared handles on a 9Ex device, writes the handles to a
   file and starts a child process that opens them on its own 9Ex device, locks and fills them, flushes and exits.
   The parent then draws with the small ones (colour check) and reports its own address space at each step.
   `ex_smoke.exe <dll> report share [n]` (n = number of 1 MB buffers, default 64). */
#define SHARE_FVF (D3DFVF_XYZRHW | D3DFVF_DIFFUSE)
struct sv { float x, y, z, rhw; DWORD c; };
static void share_child(const char *file) {
    FILE *f = fopen(file, "r");
    if (!f) { printf("child: no handle file\n"); return; }
    unsigned n = 0; fscanf(f, "%u", &n);
    IDirect3D9 *d3d; IDirect3DDevice9 *d = make_device(1, &d3d, 0);
    int opened = 0, filled = 0;
    for (unsigned i = 0; d && i < n; i++) {
        char kind[8]; unsigned size; unsigned long h;
        if (fscanf(f, "%7s %u %lx", kind, &size, &h) != 3) break;
        HANDLE sh = (HANDLE)(UINT_PTR)h; void *p = NULL; HRESULT hr;
        if (!strcmp(kind, "ib")) {
            IDirect3DIndexBuffer9 *ib = NULL;
            hr = IDirect3DDevice9_CreateIndexBuffer(d, size, D3DUSAGE_WRITEONLY, D3DFMT_INDEX16, D3DPOOL_DEFAULT, &ib, &sh);
            if (i == 0 || FAILED(hr)) printf("child: open shared IB: %s\n", hrs(hr));
            if (ib) { opened++; if (SUCCEEDED(IDirect3DIndexBuffer9_Lock(ib, 0, 0, &p, 0))) { WORD *w = p; w[0] = 0; w[1] = 1; w[2] = 2; IDirect3DIndexBuffer9_Unlock(ib); filled++; } IDirect3DIndexBuffer9_Release(ib); }
        } else {
            IDirect3DVertexBuffer9 *vb = NULL;
            hr = IDirect3DDevice9_CreateVertexBuffer(d, size, D3DUSAGE_WRITEONLY, SHARE_FVF, D3DPOOL_DEFAULT, &vb, &sh);
            if (i == 0 || FAILED(hr)) printf("child: open shared VB: %s\n", hrs(hr));
            if (vb && SUCCEEDED(IDirect3DVertexBuffer9_Lock(vb, 0, 0, &p, 0))) {
                if (!strcmp(kind, "tri")) {
                    struct sv t[3] = {{0, 0, 0, 1, 0xff00ff00}, {64, 0, 0, 1, 0xff00ff00}, {0, 64, 0, 1, 0xff00ff00}};
                    memcpy(p, t, sizeof t);
                } else memset(p, 0x5a, size);
                IDirect3DVertexBuffer9_Unlock(vb); filled++;
            }
            if (vb) { opened++; IDirect3DVertexBuffer9_Release(vb); }
        }
    }
    fclose(f);
    if (d) {   /* make sure the GPU has the data before the parent draws */
        IDirect3DQuery9 *q = NULL;
        if (SUCCEEDED(IDirect3DDevice9_CreateQuery(d, D3DQUERYTYPE_EVENT, &q)) && q) {
            IDirect3DQuery9_Issue(q, D3DISSUE_END);
            for (int k = 0; k < 2000 && IDirect3DQuery9_GetData(q, NULL, 0, D3DGETDATA_FLUSH) == S_FALSE; k++) Sleep(1);
            IDirect3DQuery9_Release(q);
        }
    }
    printf("child: opened %d, filled %d of %u\n", opened, filled, n);
    drop_device(d, d3d);
}
static void test_share(const char *dll, int n) {
    printf("-- shared default buffers filled by a child process (%d x 1 MB VB + a triangle VB + IB)\n", n);
    IDirect3D9 *d3d; IDirect3DDevice9 *d = make_device(1, &d3d, 0);
    if (!d) return;
    char file[MAX_PATH]; GetTempPathA(MAX_PATH, file); strcat(file, "ex_smoke_share.txt");
    FILE *f = fopen(file, "w");
    fprintf(f, "%d\n", n + 2);
    IDirect3DVertexBuffer9 **vb = calloc(n, sizeof *vb), *tri = NULL; IDirect3DIndexBuffer9 *ib = NULL;
    double v0 = va_used_mb();
    HRESULT hr = S_OK; int made = 0;
    for (int i = 0; i < n; i++) {
        HANDLE h = NULL;
        HRESULT r = IDirect3DDevice9_CreateVertexBuffer(d, 1 << 20, D3DUSAGE_WRITEONLY, SHARE_FVF, D3DPOOL_DEFAULT, &vb[i], &h);
        if (i == 0) hr = r;
        if (vb[i]) { made++; fprintf(f, "vb %u %lx\n", 1u << 20, (unsigned long)(UINT_PTR)h); }
    }
    HANDLE ht = NULL, hi = NULL;
    HRESULT rt = IDirect3DDevice9_CreateVertexBuffer(d, 3 * sizeof(struct sv), D3DUSAGE_WRITEONLY, SHARE_FVF, D3DPOOL_DEFAULT, &tri, &ht);
    HRESULT ri = IDirect3DDevice9_CreateIndexBuffer(d, 6, D3DUSAGE_WRITEONLY, D3DFMT_INDEX16, D3DPOOL_DEFAULT, &ib, &hi);
    ri = ib ? ri : ri;
    IDirect3DIndexBuffer9 *ibs = NULL;   /* the shared one */
    HRESULT ris = IDirect3DDevice9_CreateIndexBuffer(d, 6, D3DUSAGE_WRITEONLY, D3DFMT_INDEX16, D3DPOOL_DEFAULT, &ibs, &hi);
    if (ib) { IDirect3DIndexBuffer9_Release(ib); ib = ibs; } else ib = ibs;
    fprintf(f, "tri %u %lx\nib %u %lx\n", (unsigned)(3 * sizeof(struct sv)), (unsigned long)(UINT_PTR)ht, 6u, (unsigned long)(UINT_PTR)hi);
    fclose(f);
    double v1 = va_used_mb();
    FACT("CreateVertexBuffer DEFAULT shared (1 MB)", "%s, %d made", hrs(hr), made);
    FACT("CreateVertexBuffer DEFAULT shared (triangle)", "%s", hrs(rt));
    FACT("CreateIndexBuffer DEFAULT shared", "%s", hrs(ris));
    char exe[MAX_PATH], cmd[3 * MAX_PATH]; GetModuleFileNameA(NULL, exe, sizeof exe);
    snprintf(cmd, sizeof cmd, "\"%s\" \"%s\" report sharechild \"%s\"", exe, dll, file);
    STARTUPINFOA si = {sizeof si}; PROCESS_INFORMATION pi;
    fflush(stdout);
    if (CreateProcessA(NULL, cmd, NULL, NULL, TRUE, 0, NULL, NULL, &si, &pi)) {
        WaitForSingleObject(pi.hProcess, 60000); CloseHandle(pi.hThread); CloseHandle(pi.hProcess);
    }
    double v2 = va_used_mb();
    /* draw the child's triangle (green) into a cleared (red) render target and read a pixel inside it */
    DWORD px = 0xdeadbeef;
    IDirect3DSurface9 *rtS = NULL, *sys = NULL, *old = NULL;
    IDirect3DDevice9_CreateRenderTarget(d, 16, 16, D3DFMT_X8R8G8B8, D3DMULTISAMPLE_NONE, 0, FALSE, &rtS, NULL);
    IDirect3DDevice9_CreateOffscreenPlainSurface(d, 16, 16, D3DFMT_X8R8G8B8, D3DPOOL_SYSTEMMEM, &sys, NULL);
    if (rtS && sys && tri && ib) {
        IDirect3DDevice9_GetRenderTarget(d, 0, &old);
        IDirect3DDevice9_SetRenderTarget(d, 0, rtS);
        IDirect3DDevice9_SetDepthStencilSurface(d, NULL);
        IDirect3DDevice9_Clear(d, 0, NULL, D3DCLEAR_TARGET, 0xffff0000, 1, 0);
        IDirect3DDevice9_SetRenderState(d, D3DRS_LIGHTING, FALSE);
        IDirect3DDevice9_SetRenderState(d, D3DRS_CULLMODE, D3DCULL_NONE);
        IDirect3DDevice9_SetRenderState(d, D3DRS_ZENABLE, FALSE);
        IDirect3DDevice9_SetTexture(d, 0, NULL);
        IDirect3DDevice9_SetTextureStageState(d, 0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
        IDirect3DDevice9_SetTextureStageState(d, 0, D3DTSS_COLORARG1, D3DTA_DIFFUSE);
        IDirect3DDevice9_SetFVF(d, SHARE_FVF);
        IDirect3DDevice9_SetStreamSource(d, 0, tri, 0, sizeof(struct sv));
        IDirect3DDevice9_SetIndices(d, ib);
        IDirect3DDevice9_BeginScene(d);
        HRESULT dr = IDirect3DDevice9_DrawIndexedPrimitive(d, D3DPT_TRIANGLELIST, 0, 0, 3, 0, 1);
        IDirect3DDevice9_EndScene(d);
        FACT("DrawIndexedPrimitive with the child's buffers", "%s", hrs(dr));
        IDirect3DDevice9_GetRenderTargetData(d, rtS, sys);
        D3DLOCKED_RECT lr;
        if (SUCCEEDED(IDirect3DSurface9_LockRect(sys, &lr, NULL, D3DLOCK_READONLY))) { px = ((DWORD *)lr.pBits)[2 * lr.Pitch / 4 + 2]; IDirect3DSurface9_UnlockRect(sys); }
        IDirect3DDevice9_SetRenderTarget(d, 0, old);
        if (old) IDirect3DSurface9_Release(old);
    }
    FACT("pixel drawn from the child-filled buffers", "0x%08lx (0x0000ff00 = the child's data, 0x00ff0000 = nothing drawn)", px & 0xffffff);
    double v3 = va_used_mb();
    printf("FACT %-53s create %+.0f, child fill %+.0f, draw %+.0f MB\n", "parent address space, shared buffers", v1 - v0, v2 - v1, v3 - v2);
    if (rtS) IDirect3DSurface9_Release(rtS);
    if (sys) IDirect3DSurface9_Release(sys);
    for (int i = 0; i < n; i++) if (vb[i]) IDirect3DVertexBuffer9_Release(vb[i]);
    if (tri) IDirect3DVertexBuffer9_Release(tri);
    if (ib) IDirect3DIndexBuffer9_Release(ib);
    free(vb);
    drop_device(d, d3d);
    DeleteFileA(file);
}

/* ---- flip-model presentation (D3DSWAPEFFECT_FLIPEX) next to a game-like implicit swap chain ----
   The game's implicit swap chain is COPY, LOCKABLE_BACKBUFFER, bigger than the window (supersampling) and presented
   with a source rect. Can a FLIPEX chain do that, and if not, can an additional FLIPEX swap chain on the same window
   carry the final picture while the implicit one is never presented? Checks what reaches the screen with
   GetFrontBufferData. `ex_smoke.exe <dll> report flip` (needs a visible window on the primary monitor). */
static DWORD screen_pixel(IDirect3DDevice9 *d, HWND w) {
    POINT p = {64, 64}; ClientToScreen(w, &p);
    HMONITOR mon = MonitorFromWindow(w, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi = {sizeof mi}; GetMonitorInfoA(mon, &mi);
    D3DDISPLAYMODE dm; IDirect3DDevice9_GetDisplayMode(d, 0, &dm);
    IDirect3DSurface9 *s = NULL; DWORD c = 0xdeadbeef;
    if (FAILED(IDirect3DDevice9_CreateOffscreenPlainSurface(d, dm.Width, dm.Height, D3DFMT_A8R8G8B8, D3DPOOL_SYSTEMMEM, &s, NULL))) return c;
    HRESULT hr = IDirect3DDevice9_GetFrontBufferData(d, 0, s);
    D3DLOCKED_RECT lr;
    if (SUCCEEDED(hr) && SUCCEEDED(IDirect3DSurface9_LockRect(s, &lr, NULL, D3DLOCK_READONLY))) {
        c = ((DWORD *)((BYTE *)lr.pBits + (p.y - mi.rcMonitor.top) * lr.Pitch))[p.x - mi.rcMonitor.left] & 0xffffff;
        IDirect3DSurface9_UnlockRect(s);
    } else printf("GetFrontBufferData %s\n", hrs(hr));
    IDirect3DSurface9_Release(s);
    return c;
}
static void pump(int ms) {
    DWORD end = GetTickCount() + ms; MSG m;
    do { while (PeekMessageA(&m, NULL, 0, 0, PM_REMOVE)) { TranslateMessage(&m); DispatchMessageA(&m); } Sleep(5); } while (GetTickCount() < end);
}
static void test_flip(void) {
    SetWindowPos(g_wnd, HWND_TOPMOST, 100, 100, 256, 256, SWP_SHOWWINDOW);
    pump(300);
    RECT cr; GetClientRect(g_wnd, &cr);
    printf("-- flip model (window client %ldx%ld)\n", cr.right, cr.bottom);
    IDirect3D9Ex *d3dex = NULL;
    if (FAILED(p_create9ex(D3D_SDK_VERSION, &d3dex))) return;
    /* 1: implicit chain FLIPEX with the game's other settings */
    static const struct { UINT w, h; DWORD flags, ms; const char *name; } imp[] = {
        {0, 0, 0, 0, "implicit FLIPEX, window size"},
        {0, 0, D3DPRESENTFLAG_LOCKABLE_BACKBUFFER, 0, "implicit FLIPEX + LOCKABLE_BACKBUFFER"},
        {1024, 1024, 0, 0, "implicit FLIPEX, backbuffer 4x the window"},
    };
    for (int i = 0; i < 3; i++) for (UINT bbc = 1; bbc <= 2; bbc++) {
        D3DPRESENT_PARAMETERS pp; pp_init(&pp);
        pp.SwapEffect = D3DSWAPEFFECT_FLIPEX; pp.BackBufferCount = bbc; pp.Flags = imp[i].flags;
        pp.BackBufferWidth = imp[i].w; pp.BackBufferHeight = imp[i].h;
        IDirect3DDevice9Ex *dex = NULL;
        HRESULT hr = IDirect3D9Ex_CreateDeviceEx(d3dex, g_adapter, D3DDEVTYPE_HAL, g_wnd, D3DCREATE_HARDWARE_VERTEXPROCESSING, &pp, NULL, &dex);
        char n[96]; snprintf(n, sizeof n, "%s, %u backbuffer(s)", imp[i].name, bbc);
        FACT(n, "%s", hrs(hr));
        if (dex) {
            if (i == 2) {
                RECT sr = {0, 0, 256, 256};
                HRESULT a = IDirect3DDevice9Ex_PresentEx(dex, &sr, NULL, NULL, NULL, 0);
                FACT("  Present with a source rect", "%s", hrs(a));
            }
            IDirect3DDevice9Ex_Release(dex);
        }
    }
    /* 2: game-like implicit COPY chain + additional FLIPEX chain */
    D3DPRESENT_PARAMETERS pp; pp_init(&pp);
    pp.BackBufferWidth = 1024; pp.BackBufferHeight = 1024; pp.SwapEffect = D3DSWAPEFFECT_COPY;
    pp.Flags = D3DPRESENTFLAG_LOCKABLE_BACKBUFFER; pp.BackBufferFormat = D3DFMT_X8R8G8B8;
    IDirect3DDevice9Ex *dex = NULL;
    HRESULT hr = IDirect3D9Ex_CreateDeviceEx(d3dex, g_adapter, D3DDEVTYPE_HAL, g_wnd, D3DCREATE_HARDWARE_VERTEXPROCESSING, &pp, NULL, &dex);
    FACT("game-like implicit COPY chain 1024x1024", "%s", hrs(hr));
    if (!dex) { IDirect3D9Ex_Release(d3dex); return; }
    IDirect3DDevice9 *d = (IDirect3DDevice9 *)dex;
    UINT lat = 0; IDirect3DDevice9Ex_GetMaximumFrameLatency(dex, &lat);
    FACT("GetMaximumFrameLatency (default)", "%u", lat);
    HRFACT("SetMaximumFrameLatency(1)", IDirect3DDevice9Ex_SetMaximumFrameLatency(dex, 1), D3D_OK);
    IDirect3DSurface9 *bb = NULL; IDirect3DDevice9_GetBackBuffer(d, 0, 0, D3DBACKBUFFER_TYPE_MONO, &bb);
    IDirect3DDevice9_ColorFill(d, bb, NULL, 0xff0000ff);   /* blue through the COPY chain first */
    RECT sr = {0, 0, cr.right, cr.bottom};
    IDirect3DDevice9_Present(d, &sr, NULL, NULL, NULL);
    pump(200);
    FACT("screen after the COPY chain's Present (blue)", "%06lx", screen_pixel(d, g_wnd));
    for (UINT bbc = 1; bbc <= 2; bbc++) {
        D3DPRESENT_PARAMETERS fp; pp_init(&fp);
        fp.BackBufferWidth = (UINT)cr.right; fp.BackBufferHeight = (UINT)cr.bottom; fp.BackBufferCount = bbc;
        fp.SwapEffect = D3DSWAPEFFECT_FLIPEX; fp.EnableAutoDepthStencil = FALSE; fp.AutoDepthStencilFormat = 0;
        fp.PresentationInterval = D3DPRESENT_INTERVAL_ONE;
        IDirect3DSwapChain9 *sc = NULL;
        hr = IDirect3DDevice9_CreateAdditionalSwapChain(d, &fp, &sc);
        char n[96]; snprintf(n, sizeof n, "additional FLIPEX chain, %u backbuffer(s)", bbc);
        FACT(n, "%s", hrs(hr));
        if (!sc) continue;
        static const DWORD col[3] = {0xffff0000, 0xff00ff00, 0xffffff00};
        for (int k = 0; k < 3; k++) {
            IDirect3DSurface9 *fb = NULL;
            IDirect3DSwapChain9_GetBackBuffer(sc, 0, D3DBACKBUFFER_TYPE_MONO, &fb);
            IDirect3DDevice9_ColorFill(d, bb, NULL, col[k]);
            HRESULT s = IDirect3DDevice9_StretchRect(d, bb, &sr, fb, NULL, D3DTEXF_POINT);
            HRESULT p = IDirect3DSwapChain9_Present(sc, NULL, NULL, NULL, NULL, 0);
            pump(200);
            snprintf(n, sizeof n, "  frame %d: StretchRect, Present, screen", k);
            FACT(n, "%s, %s, %06lx (want %06lx)", hrs(s), hrs(p), screen_pixel(d, g_wnd), col[k] & 0xffffff);
            if (fb) IDirect3DSurface9_Release(fb);
        }
        RECT r2 = {0, 0, 64, 64};
        FACT("  Present with a source rect", "%s", hrs(IDirect3DSwapChain9_Present(sc, &r2, NULL, NULL, NULL, 0)));
        FACT("  Present with a dest rect", "%s", hrs(IDirect3DSwapChain9_Present(sc, NULL, &r2, NULL, NULL, 0)));
        /* frame pacing: 120 presents with latency 1 */
        LARGE_INTEGER f, t0, t1; QueryPerformanceFrequency(&f); QueryPerformanceCounter(&t0);
        for (int k = 0; k < 120; k++) {
            IDirect3DSurface9 *fb = NULL; IDirect3DSwapChain9_GetBackBuffer(sc, 0, D3DBACKBUFFER_TYPE_MONO, &fb);
            IDirect3DDevice9_StretchRect(d, bb, &sr, fb, NULL, D3DTEXF_POINT);
            if (fb) IDirect3DSurface9_Release(fb);
            IDirect3DSwapChain9_Present(sc, NULL, NULL, NULL, NULL, 0);
        }
        QueryPerformanceCounter(&t1);
        FACT("  120 presents, interval ONE", "%.1f fps", 120.0 * f.QuadPart / (double)(t1.QuadPart - t0.QuadPart));
        /* the implicit chain's backbuffer keeps its contents (never presented) */
        IDirect3DSurface9 *sys = NULL; D3DLOCKED_RECT lr;
        IDirect3DDevice9_CreateOffscreenPlainSurface(d, 1024, 1024, D3DFMT_X8R8G8B8, D3DPOOL_SYSTEMMEM, &sys, NULL);
        if (sys && SUCCEEDED(IDirect3DDevice9_GetRenderTargetData(d, bb, sys)) && SUCCEEDED(IDirect3DSurface9_LockRect(sys, &lr, NULL, D3DLOCK_READONLY))) {
            FACT("  implicit backbuffer still holds the last fill", "%06lx", *(DWORD *)lr.pBits & 0xffffff);
            IDirect3DSurface9_UnlockRect(sys);
        }
        if (sys) IDirect3DSurface9_Release(sys);
        /* Reset with the chain alive returns D3D_OK on Windows' d3d9, but drawing to the chain afterwards crashed
           (2026-12-05): release it before Reset and create a new one */
        IDirect3DSwapChain9_Release(sc); sc = NULL;
        hr = IDirect3DDevice9_Reset(d, &pp);
        FACT("  Reset after releasing the FLIPEX chain", "%s", hrs(hr));
        if (SUCCEEDED(hr)) {
            IDirect3DSurface9_Release(bb); bb = NULL; IDirect3DDevice9_GetBackBuffer(d, 0, 0, D3DBACKBUFFER_TYPE_MONO, &bb);
            hr = IDirect3DDevice9_CreateAdditionalSwapChain(d, &fp, &sc);
            IDirect3DSurface9 *fb = NULL;
            if (sc) IDirect3DSwapChain9_GetBackBuffer(sc, 0, D3DBACKBUFFER_TYPE_MONO, &fb);
            if (fb) IDirect3DDevice9_ColorFill(d, fb, NULL, 0xffff00ff);
            HRESULT p = sc ? IDirect3DSwapChain9_Present(sc, NULL, NULL, NULL, NULL, 0) : E_FAIL;
            pump(200);
            FACT("  after Reset: new chain, Present, screen", "%s, %s, %06lx (want ff00ff)", hrs(hr), hrs(p), screen_pixel(d, g_wnd));
            if (fb) IDirect3DSurface9_Release(fb);
        }
        if (sc) IDirect3DSwapChain9_Release(sc);
        /* back to the COPY chain */
        IDirect3DDevice9_ColorFill(d, bb, NULL, 0xff00ffff);
        hr = IDirect3DDevice9_Present(d, &sr, NULL, NULL, NULL);
        pump(200);
        FACT("  COPY chain again after the FLIPEX chain: Present, screen", "%s, %06lx (want 00ffff)", hrs(hr), screen_pixel(d, g_wnd));
    }
    if (bb) IDirect3DSurface9_Release(bb);
    IDirect3DDevice9Ex_Release(dex);
    IDirect3D9Ex_Release(d3dex);
}

/* the memory probes each run in a fresh process: the runtime keeps address space it reserved for earlier devices */
static int run_child(const char *dll, const char *section, int idx) {
    char exe[MAX_PATH], cmd[2 * MAX_PATH + 64];
    GetModuleFileNameA(NULL, exe, sizeof exe);
    snprintf(cmd, sizeof cmd, "\"%s\" \"%s\" report %s %d", exe, dll, section, idx);
    STARTUPINFOA si = {sizeof si}; PROCESS_INFORMATION pi;
    fflush(stdout);
    if (!CreateProcessA(NULL, cmd, NULL, NULL, TRUE, 0, NULL, NULL, &si, &pi)) return -1;
    WaitForSingleObject(pi.hProcess, 60000);
    DWORD code = 1; GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hThread); CloseHandle(pi.hProcess);
    return (int)code;
}

static LRESULT CALLBACK wndproc(HWND h, UINT m, WPARAM w, LPARAM l) { return DefWindowProcA(h, m, w, l); }

int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IONBF, 0);
    if (argc < 2) { printf("usage: ex_smoke.exe <d3d9.dll> [check|report]\n"); return 2; }
    if (argc >= 3 && !strcmp(argv[2], "report")) g_check = 0;
    if (getenv("EX_SMOKE_ADAPTER")) g_adapter = (UINT)atoi(getenv("EX_SMOKE_ADAPTER"));
    HMODULE dll = LoadLibraryA(argv[1]);
    if (!dll) { printf("FAIL: LoadLibrary %s: %lu\n", argv[1], GetLastError()); return 1; }
    p_create9 = (IDirect3D9 *(WINAPI *)(UINT))GetProcAddress(dll, "Direct3DCreate9");
    p_create9ex = (HRESULT (WINAPI *)(UINT, IDirect3D9Ex **))GetProcAddress(dll, "Direct3DCreate9Ex");
    int section_idx = argc >= 5 ? atoi(argv[4]) : -1;
    int only_mem = argc >= 4 && !strcmp(argv[3], "mem"), only_buf = argc >= 4 && (!strcmp(argv[3], "bufmem") || !strncmp(argv[3], "share", 5));
    if (!only_mem && !only_buf) printf("runtime %s, mode %s\n", argv[1], g_check ? "check" : "report");
    if (!only_mem && !only_buf) FACT("Direct3DCreate9Ex export", "%s", p_create9ex ? "yes" : "no");
    if (!p_create9 || !p_create9ex) { printf("FAIL: missing exports\n"); return 1; }
    if (!only_mem && !only_buf) {
        IDirect3D9 *q = p_create9(D3D_SDK_VERSION); D3DADAPTER_IDENTIFIER9 id = {0};
        if (q) { IDirect3D9_GetAdapterIdentifier(q, g_adapter, 0, &id); IDirect3D9_Release(q); }
        printf("adapter %u: %s (%s)\n", g_adapter, id.Description, id.Driver);
    }

    WNDCLASSA wc = {0}; wc.lpfnWndProc = wndproc; wc.hInstance = GetModuleHandleA(NULL); wc.lpszClassName = "ExSmoke";
    RegisterClassA(&wc);
    g_wnd = CreateWindowExA(0, "ExSmoke", "ex_smoke", WS_OVERLAPPEDWINDOW, 0, 0, 256, 256, NULL, NULL, wc.hInstance, NULL);

    if (argc >= 5 && !strcmp(argv[3], "sharechild")) { share_child(argv[4]); DestroyWindow(g_wnd); return 0; }
    if (argc >= 4 && !strcmp(argv[3], "flip")) { test_flip(); DestroyWindow(g_wnd); return 0; }
    if (argc >= 4 && !strcmp(argv[3], "share")) { test_share(argv[1], argc >= 5 ? atoi(argv[4]) : 64); DestroyWindow(g_wnd); return 0; }
    if (only_mem || only_buf) {
        if (only_mem) test_memory(section_idx); else test_bufmem(section_idx);
        DestroyWindow(g_wnd); return 0;
    }
    IDirect3D9 *d3d; IDirect3DDevice9 *d;
    /* IDirect3D9Ex::CreateDevice (the plain method, what the game calls): does it give an Ex-behaving device? */
    printf("-- CreateDevice on an IDirect3D9Ex\n");
    d = make_device(1, &d3d, 1);
    if (d) {
        IDirect3DDevice9Ex *dex = NULL; IDirect3DTexture9 *t = NULL;
        HRESULT hr = IDirect3DDevice9_QueryInterface(d, &IID_IDirect3DDevice9Ex, (void **)&dex);
        FACT("  QueryInterface(IDirect3DDevice9Ex)", "%s", hrs(hr));
        if (dex) IDirect3DDevice9Ex_Release(dex);
        hr = IDirect3DDevice9_CreateTexture(d, 16, 16, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &t, NULL);
        FACT("  CreateTexture MANAGED on it", "%s", hrs(hr));
        if (t) IDirect3DTexture9_Release(t);
    }
    drop_device(d, d3d);

    d = make_device(1, &d3d, 0);
    if (!d) { printf("FAIL: no Ex device\n"); return 1; }
    printf("-- CreateDeviceEx: ok\n");
    test_pools(d);
    test_locks(d);
    test_update(d);
    test_reset(d, 1);
    drop_device(d, d3d);
    d = make_device(0, &d3d, 0);
    if (d) test_reset(d, 0);
    drop_device(d, d3d);
    for (int i = 0; i < 4; i++) run_child(argv[1], "mem", i);
    for (int i = 0; i < 13; i++) run_child(argv[1], "bufmem", i);

    DestroyWindow(g_wnd);
    printf("ex_smoke: %s\n", g_fail ? "FAILED" : "ok");
    return g_fail ? 1 : 0;
}
