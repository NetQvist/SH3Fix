// device.c - hooks on the runtime selected by proxy.c: the game's device is created
// windowed at the game's backbuffer size ([Resolution] DisplayWidth/Height, 1920x1080), optionally with a bigger real
// backbuffer (output scaling, supersampling, widescreen), and presented pillarboxed or 1:1 into the window.
// Acts only on the game device (focus/device window == the "3D-Engine" window); the intro's DirectShow devices go
// through the same code. See docs/display.md and docs/sh3fix.md.
#include "sh3fix.h"

IDirect3DDevice9 *g_dev;
volatile LONG g_bbW, g_bbH;
LONG g_realW, g_realH;
IDirect3DSurface9 *g_bbSurf;           /* real backbuffer surface (pointer only, for comparisons) */
static int g_rtIsBB = 1;               /* render target 0 is the backbuffer */
static D3DVIEWPORT9 g_realVp;          /* last real viewport set */
float g_vpScale = 1.0f;                /* real/game width of the last game viewport (particles.c) */
static unsigned g_presents;

static void log_pp(const char *tag, const D3DPRESENT_PARAMETERS *p) {
    slog("%s: %ux%u fmt=%d ms=%d swap=%d hwnd=%p windowed=%d flags=0x%lx refresh=%u interval=0x%x", tag,
         p->BackBufferWidth, p->BackBufferHeight, p->BackBufferFormat, p->MultiSampleType, p->SwapEffect,
         (void *)p->hDeviceWindow, p->Windowed, p->Flags, p->FullScreen_RefreshRateInHz, p->PresentationInterval);
}
/* Kernel.dll's D3DPRESENT_PARAMETERS global: W,H used for the camera viewports. */
static void log_kernel_size(const char *tag) {
    if (g_kernel) slog("%s: Kernel pp global = %dx%d windowed=%d", tag, FIELD(g_kernel, KERNEL_PP_GLOBAL, int),
                       FIELD(g_kernel, KERNEL_PP_GLOBAL + 4, int), FIELD(g_kernel, KERNEL_PP_GLOBAL + 0x20, int));
}
static void log_rect(const char *tag, const RECT *r) {
    if (r) slog("    %s = %ld,%ld,%ld,%ld", tag, r->left, r->top, r->right, r->bottom);
    else slog("    %s = NULL", tag);
}

/* ---------- present parameters ---------- */
/* Game backbuffer size: goes into the caller's present parameters in place. Kernel passes its global, so the whole
   engine (camera viewports, interface layout) then runs at that size. */
static void display_size(D3DPRESENT_PARAMETERS *p) {
    if (cfg.disp_w <= 0 || cfg.disp_h <= 0) return;
    if (p->BackBufferWidth == (UINT)cfg.disp_w && p->BackBufferHeight == (UINT)cfg.disp_h) return;
    slog("  game backbuffer %ux%u -> %dx%d (DisplayWidth/DisplayHeight)", p->BackBufferWidth, p->BackBufferHeight, cfg.disp_w, cfg.disp_h);
    p->BackBufferWidth = (UINT)cfg.disp_w;
    p->BackBufferHeight = (UINT)cfg.disp_h;
}

static void force_pp(D3DPRESENT_PARAMETERS *p) {
    p->Windowed = TRUE;
    p->FullScreen_RefreshRateInHz = 0;
    if (p->MultiSampleType == D3DMULTISAMPLE_NONE) p->SwapEffect = D3DSWAPEFFECT_COPY; /* needed for a dest rect */
    if (!p->hDeviceWindow) p->hDeviceWindow = g_hwnd;
}

static int is_game_pp(HWND focus, const D3DPRESENT_PARAMETERS *p) {
    return g_hwnd && (focus == g_hwnd || (p && p->hDeviceWindow == g_hwnd));
}

/* Real backbuffer size. The device gets it, but the caller's struct (Kernel's present-params global, passed in
   place) is given back the game's size so the game keeps running at it (ws_leave).
   Widescreen = monitor size (wider aspect, Hor+). Otherwise [Display] OutputWidth/Height (same aspect = plain
   supersampling of the whole frame, e.g. 2560x1440); -1 = largest size with the game's aspect that fits the monitor.
   Both times Supersample.
   On another runtime ([System] D3D9Dll, e.g. DXVK) with black bars and Supersample=1, 2x supersampling is switched on
   automatically: DXVK draws a Present whose dest rect is not the whole window through GDI (slow; item 44 in
   docs/sh3fix.md), and the bars only fit into the backbuffer (ss_downsample's window-shaped region) when it is
   bigger than the image. */
static int g_ssActive = 1;             /* supersampling factor in use (1 = off) */
int post_supersample(void) { return g_ssActive; }
/* Would the picture (ow x oh) get black bars in the game window? */
static int needs_bars(LONG ow, LONG oh) {
    RECT c;
    LONG cw = g_mon.right - g_mon.left, ch = g_mon.bottom - g_mon.top;
    if (g_hwnd && GetClientRect(g_hwnd, &c) && c.right > 0 && c.bottom > 0) { cw = c.right; ch = c.bottom; }
    return cw > 0 && ch > 0 && ow > 0 && oh > 0 && (LONGLONG)cw * oh != (LONGLONG)ch * ow;
}
static void ws_enter(D3DPRESENT_PARAMETERS *p, UINT *vw, UINT *vh) {
    *vw = p->BackBufferWidth; *vh = p->BackBufferHeight;
    LONG mw = g_mon.right - g_mon.left, mh = g_mon.bottom - g_mon.top;
    LONG ow = (LONG)*vw, oh = (LONG)*vh;
    /* Nothing to widen: behave as with [Widescreen] Enabled=0, so OutputWidth/Height count (they are ignored with it on) */
    if (cfg.widescreen && !((float)mw / mh > (float)*vw / *vh + 0.01f)) {
        cfg.widescreen = 0;
        slog("widescreen: the monitor (%ldx%ld) is not wider than the game's %ux%u, off; OutputWidth/OutputHeight apply", mw, mh, *vw, *vh);
    }
    if (cfg.widescreen) { ow = mw; oh = mh; }
    else if (cfg.out_w < 0 || cfg.out_h < 0) {
        if ((LONGLONG)mw * *vh > (LONGLONG)mh * *vw) { oh = mh; ow = (LONG)((LONGLONG)mh * *vw / *vh); }
        else { ow = mw; oh = (LONG)((LONGLONG)mw * *vh / *vw); }
    } else if (cfg.out_w > 0 && cfg.out_h > 0) { ow = cfg.out_w; oh = cfg.out_h; }
    g_ssActive = cfg.supersample;
    if (g_ssActive < 2 && g_altD3d9 && cfg.pillarbox && !cfg.widescreen && needs_bars(ow, oh)) {
        g_ssActive = 2;
        static int logged;
        if (!logged++) slog("supersample: 2x switched on automatically (D3D9Dll runtime with black bars; DXVK would draw them through GDI)");
    }
    ow *= g_ssActive; oh *= g_ssActive;
    if ((UINT)ow == *vw && (UINT)oh == *vh) return;
    p->BackBufferWidth = (UINT)ow; p->BackBufferHeight = (UINT)oh;
}
static void ws_leave(D3DPRESENT_PARAMETERS *p, UINT vw, UINT vh, HRESULT hr) {
    if (SUCCEEDED(hr) && (p->BackBufferWidth != vw || p->BackBufferHeight != vh)) {
        g_realW = (LONG)p->BackBufferWidth; g_realH = (LONG)p->BackBufferHeight;
        slog("  output: real backbuffer %ldx%ld, game keeps %ux%u (%s)", g_realW, g_realH, vw, vh,
             cfg.widescreen ? "widescreen" : "scaled");
    }
    p->BackBufferWidth = vw; p->BackBufferHeight = vh;
}

/* ---------- supersampling ----------
   The real backbuffer is Supersample x the output size. Before Present it is box-filtered down by repeated
   2x2 halving (StretchRect with linear filtering samples exactly between 4 pixels = their average) into
   intermediate render targets, and the result is copied back 1:1 into the top-left corner of the backbuffer,
   which Present then shows via a source rectangle.
   With fullWindow (scaled output on another runtime, [System] D3D9Dll): the corner region gets the window's aspect
   instead, with the image centred in it and black bars around, so Present can cover the whole window (dst NULL).
   DXVK presents any windowed Present whose dest rect is not the whole client area through GDI: GetDC on the whole
   backbuffer + StretchBlt every frame, a readback of up to 127 MB per frame at 7680x4320 that also needs that much
   free address space; OAE hung and crashed in d3d9.dll there (2026-12-04, DXVK 3.2 d3d9_swapchain.cpp,
   UpdatePresentRegion/m_partialCopy). */
static IDirect3DSurface9 *g_ssTmp[3], *g_ssSave;   /* halving chain; saved backbuffer corner */
static UINT g_ssSaveW, g_ssSaveH;
static int g_ssSaved, g_ssWindowShaped;   /* last ss_downsample result has the window's aspect */
static IDirect3DSurface9 *g_ssImg;        /* last halving target of the last ss_downsample: the image without bars */
static void ss_release(void) {
    g_ssImg = NULL;
    for (int i = 0; i < 3; i++) if (g_ssTmp[i]) { IDirect3DSurface9_Release(g_ssTmp[i]); g_ssTmp[i] = NULL; }
    if (g_ssSave) { IDirect3DSurface9_Release(g_ssSave); g_ssSave = NULL; }
    g_ssSaved = 0; g_ssSaveW = g_ssSaveH = 0;
}
/* After Present: put back the backbuffer corner the downsampled image overwrote. The game keeps the backbuffer
   between frames (COPY swap) and some interface-only screens don't redraw everything. */
static void ss_restore(IDirect3DDevice9 *dev, const RECT *r) {
    IDirect3DSurface9 *bb = NULL;
    if (!g_ssSaved || !g_ssSave) return;
    g_ssSaved = 0;
    if (SUCCEEDED(IDirect3DDevice9_GetBackBuffer(dev, 0, 0, D3DBACKBUFFER_TYPE_MONO, &bb)) && bb) {
        IDirect3DDevice9_StretchRect(dev, g_ssSave, NULL, bb, r, D3DTEXF_POINT);
        IDirect3DSurface9_Release(bb);
    }
}
/* Region of the window's aspect around a w x h image that fits in a bw x bh backbuffer: *rw x *rh with the image at
   (*ox,*oy). Returns 0 when the window size is unknown or the region doesn't fit. */
static int ss_window_region(UINT w, UINT h, UINT bw, UINT bh, UINT *rw, UINT *rh, UINT *ox, UINT *oy) {
    RECT c;
    if (!g_hwnd || !GetClientRect(g_hwnd, &c) || c.right <= 0 || c.bottom <= 0) return 0;
    *rw = w; *rh = h; *ox = *oy = 0;
    if ((ULONGLONG)c.right * h > (ULONGLONG)c.bottom * w) {   /* window wider: bars left and right */
        *rw = (UINT)(((ULONGLONG)h * c.right + c.bottom / 2) / c.bottom); *ox = (*rw - w) / 2;
    } else {                                                   /* window taller: bars top and bottom */
        *rh = (UINT)(((ULONGLONG)w * c.bottom + c.right / 2) / c.right); *oy = (*rh - h) / 2;
    }
    return *rw <= bw && *rh <= bh;
}
static int ss_downsample(IDirect3DDevice9 *dev, RECT *outSrc, int fullWindow) {
    if (g_ssActive <= 1 || g_realW <= 0) return 0;
    IDirect3DSurface9 *bb = NULL;
    if (FAILED(IDirect3DDevice9_GetBackBuffer(dev, 0, 0, D3DBACKBUFFER_TYPE_MONO, &bb)) || !bb) return 0;
    D3DSURFACE_DESC dd; IDirect3DSurface9_GetDesc(bb, &dd);
    IDirect3DSurface9 *src = bb;
    UINT w = dd.Width, h = dd.Height;
    int ok = 1;
    for (int lvl = 0, f = g_ssActive; f > 1 && lvl < 3; lvl++, f /= 2) {
        w /= 2; h /= 2;
        if (!g_ssTmp[lvl] && FAILED(IDirect3DDevice9_CreateRenderTarget(dev, w, h, dd.Format, D3DMULTISAMPLE_NONE, 0, FALSE, &g_ssTmp[lvl], NULL))) {
            slog("supersample: CreateRenderTarget %ux%u failed", w, h); ok = 0; break;
        }
        if (FAILED(IDirect3DDevice9_StretchRect(dev, src, NULL, g_ssTmp[lvl], NULL, D3DTEXF_LINEAR))) { ok = 0; break; }
        src = g_ssTmp[lvl];
    }
    g_ssImg = ok && src != bb ? src : NULL;
    UINT rw = w, rh = h, ox = 0, oy = 0;
    g_ssWindowShaped = 0;
    if (ok && fullWindow) {
        if (ss_window_region(w, h, dd.Width, dd.Height, &rw, &rh, &ox, &oy)) g_ssWindowShaped = 1;
        else { rw = w; rh = h; ox = oy = 0; }
    }
    RECT r = {0, 0, (LONG)rw, (LONG)rh}, img = {(LONG)ox, (LONG)oy, (LONG)(ox + w), (LONG)(oy + h)};
    if (ok && g_ssSave && (g_ssSaveW != rw || g_ssSaveH != rh)) { IDirect3DSurface9_Release(g_ssSave); g_ssSave = NULL; }
    if (ok && !g_ssSave) {
        if (FAILED(IDirect3DDevice9_CreateRenderTarget(dev, rw, rh, dd.Format, D3DMULTISAMPLE_NONE, 0, FALSE, &g_ssSave, NULL))) g_ssSave = NULL;
        else { g_ssSaveW = rw; g_ssSaveH = rh; }
    }
    g_ssSaved = ok && g_ssSave && SUCCEEDED(IDirect3DDevice9_StretchRect(dev, bb, &r, g_ssSave, NULL, D3DTEXF_POINT));
    if (ok && (rw != w || rh != h)) {   /* black bars around the image */
        RECT bars[2] = {{0, 0, (LONG)ox, (LONG)rh}, {(LONG)(ox + w), 0, (LONG)rw, (LONG)rh}};
        if (oy) { bars[0] = (RECT){0, 0, (LONG)rw, (LONG)oy}; bars[1] = (RECT){0, (LONG)(oy + h), (LONG)rw, (LONG)rh}; }
        for (int i = 0; i < 2; i++)
            if (bars[i].right > bars[i].left && bars[i].bottom > bars[i].top) IDirect3DDevice9_ColorFill(dev, bb, &bars[i], 0xff000000);
        static int logged;
        if (!logged++) slog("supersample: image %ux%u centred in a %ux%u window-shaped region, presented to the whole window (%s)",
                            w, h, rw, rh, g_altD3d9 ? "D3D9Dll runtime" : "test");
    }
    if (ok) ok = SUCCEEDED(IDirect3DDevice9_StretchRect(dev, src, NULL, bb, &img, D3DTEXF_POINT));
    IDirect3DSurface9_Release(bb);
    if (ok) *outSrc = r;
    return ok;
}

/* ---------- device methods ---------- */
static HRESULT (WINAPI *o_SetViewport)(IDirect3DDevice9 *, const D3DVIEWPORT9 *);
static HRESULT (WINAPI *o_Clear)(IDirect3DDevice9 *, DWORD, const D3DRECT *, DWORD, D3DCOLOR, float, DWORD);

static void ws_refresh_bb(IDirect3DDevice9 *dev) {
    IDirect3DSurface9 *s = NULL;
    g_bbSurf = NULL; g_rtIsBB = 1;
    if (SUCCEEDED(IDirect3DDevice9_GetBackBuffer(dev, 0, 0, D3DBACKBUFFER_TYPE_MONO, &s)) && s) {
        g_bbSurf = s;
        IDirect3DSurface9_Release(s);
    }
}

static void repaint(void) { if (g_hwnd) { InvalidateRect(g_hwnd, NULL, TRUE); UpdateWindow(g_hwnd); apply_clip(); } }

/* Did the frame being built clear the backbuffer across the full real width (the 3D scene, which redraws the
   side areas)? Set by h_Clear, reset at each Present. */
static int g_sidesCleared;
static HRESULT WINAPI h_Clear(IDirect3DDevice9 *dev, DWORD n, const D3DRECT *r, DWORD flags, D3DCOLOR c, float z, DWORD st) {
    if (dev == g_dev && g_realW > 0 && g_rtIsBB && (flags & D3DCLEAR_TARGET) && (!n || !r) &&
        g_realVp.X == 0 && (LONG)g_realVp.Width >= g_realW)
        g_sidesCleared = 1;
    return o_Clear(dev, n, r, flags, c, z, st);
}

/* Black out the side areas outside the centred interface region; views that only redraw that region
   (periscope/TDC screens) would otherwise leave stale pixels and cursor trails there. */
static void ws_clear_sides(IDirect3DDevice9 *dev) {
    float s = (float)g_realH / (float)g_bbH;
    LONG cw = (LONG)(g_bbW * s + 0.5f), off = (g_realW - cw) / 2;
    if (off <= 0 || !o_Clear || !o_SetViewport) return;
    D3DVIEWPORT9 full = {0, 0, (DWORD)g_realW, (DWORD)g_realH, 0.0f, 1.0f}, keep = g_realVp;
    D3DRECT r[2] = {{0, 0, off, g_realH}, {off + cw, 0, g_realW, g_realH}};
    o_SetViewport(dev, &full);
    o_Clear(dev, 2, r, D3DCLEAR_TARGET, 0xff000000, 1.0f, 0);
    if (keep.Width) o_SetViewport(dev, &keep);
}

/* A pillarboxed Present with a dest rect on another runtime: DXVK shows it through GDI (see ss_downsample). */
static void alt_gdi_note(void) {
    static int warned;
    if (g_altD3d9 && cfg.pillarbox && !warned++)
        slog("note: pillarboxed Present with a dest rect on the D3D9Dll runtime; DXVK shows such frames through GDI (slow, "
             "needs free memory the size of the backbuffer). Use Supersample=2 or 4 (bars drawn into the backbuffer) or [Widescreen] Enabled=1");
}
static HRESULT (WINAPI *o_Present)(IDirect3DDevice9 *, const RECT *, const RECT *, HWND, const RGNDATA *);

/* ---------- flip-model presentation ([System] FlipModel, 9Ex device only) ----------
   A FLIPEX swap chain can't be the game's own (implicit) one: it rejects LOCKABLE_BACKBUFFER, which the game asks
   for, and Present with a source or dest rect, which supersampling and the pillarbox need; and its backbuffer
   contents are undefined after Present, while the game relies on COPY keeping them. So the implicit chain stays
   as it is and is never presented; an additional FLIPEX chain of the window's client size gets the picture each
   frame (StretchRect of the src rect into the dst rect, black around it) and is presented instead. Measured with
   ex_smoke `report flip` (docs/d3d9ex.md "Flip model"): correct picture on screen, vsync at the refresh rate,
   the implicit backbuffer keeps its contents. The chain is released before Reset (drawing to a chain that was alive
   across Reset crashed) and recreated at the next Present or when the client size changes. Once the window has
   been flipped, a COPY Present no longer shows: there is no going back for that window.
   The chain is always X8R8G8B8 (no alpha), whatever the game's backbuffer format: with the game's A8R8G8B8 the
   first frames looked right, then older frames showed through the new ones (OAE menu and loading screens,
   2026-12-05, borderless window covering the monitor). Likely cause: once Windows shows a full-screen flip chain
   directly (independent flip / overlay plane) instead of composing it, it can blend by the buffer's alpha, and
   the game leaves arbitrary alpha in its backbuffer. A bordered test window (always composed) never showed it. */
int g_inRuntimePresent;          /* inside the flip chain's Present (device.c d3d_runtime_call) or one of post.c's passes */
static IDirect3DSwapChain9 *g_flip;
static UINT g_flipW, g_flipH;
static int g_flipOff, g_flipShown;   /* given up (before any flip) / a flip Present succeeded */
static unsigned g_flipMade;
static void flip_release(void) {
    if (g_flip) { IDirect3DSwapChain9_Release(g_flip); g_flip = NULL; }
    g_flipW = g_flipH = 0;
}
static int flip_wanted(HWND w) { return cfg.flip_model && g_exDevice && !g_flipOff && g_hwnd && (!w || w == g_hwnd); }
static IDirect3DSwapChain9 *flip_chain(IDirect3DDevice9 *dev, UINT cw, UINT ch) {
    if (g_flip && (g_flipW != cw || g_flipH != ch)) flip_release();
    if (g_flip) return g_flip;
    D3DPRESENT_PARAMETERS p;
    memset(&p, 0, sizeof p);
    p.BackBufferWidth = cw; p.BackBufferHeight = ch; p.BackBufferFormat = D3DFMT_X8R8G8B8; p.BackBufferCount = 2;
    p.SwapEffect = D3DSWAPEFFECT_FLIPEX; p.hDeviceWindow = g_hwnd; p.Windowed = TRUE;
    p.PresentationInterval = D3DPRESENT_INTERVAL_ONE;
    HRESULT hr = IDirect3DDevice9_CreateAdditionalSwapChain(dev, &p, &g_flip);
    if (FAILED(hr) || !g_flip) {
        g_flip = NULL;
        if (!g_flipShown) { g_flipOff = 1; slog("flip model: CreateAdditionalSwapChain %ux%u failed (0x%lx): off, the game's own Present", cw, ch, hr); }
        else { static int n; if (n++ < 10) slog("flip model: CreateAdditionalSwapChain %ux%u failed (0x%lx), frame not shown", cw, ch, hr); }
        return NULL;
    }
    g_flipW = cw; g_flipH = ch;
    if (g_flipMade++ < 10) slog("flip model: swap chain %ux%u format %d, 2 buffers, synced to the refresh rate", cw, ch, p.BackBufferFormat);
    return g_flip;
}
/* Present through the flip chain: src (backbuffer pixels, NULL = all) into dst (client pixels, NULL = all).
   Returns 0 when the flip chain isn't used (then the caller presents normally). */
static int flip_present(IDirect3DDevice9 *dev, const RECT *src, const RECT *dst, HRESULT *out) {
    RECT c;
    if (!GetClientRect(g_hwnd, &c) || c.right <= 0 || c.bottom <= 0) { *out = D3D_OK; return 1; }   /* minimised */
    IDirect3DSurface9 *bb = NULL, *fb = NULL;
    if (FAILED(IDirect3DDevice9_GetBackBuffer(dev, 0, 0, D3DBACKBUFFER_TYPE_MONO, &bb)) || !bb) return 0;
    D3DSURFACE_DESC dd; IDirect3DSurface9_GetDesc(bb, &dd);
    IDirect3DSwapChain9 *sc = flip_chain(dev, (UINT)c.right, (UINT)c.bottom);
    if (!sc) { IDirect3DSurface9_Release(bb); if (g_flipOff) return 0; *out = D3D_OK; return 1; }
    HRESULT hr = IDirect3DSwapChain9_GetBackBuffer(sc, 0, D3DBACKBUFFER_TYPE_MONO, &fb);
    if (SUCCEEDED(hr) && fb) {
        RECT s = src ? *src : (RECT){0, 0, (LONG)dd.Width, (LONG)dd.Height};
        RECT d = dst ? *dst : c;
        if (d.left < 0) d.left = 0;
        if (d.top < 0) d.top = 0;
        if (d.right > c.right) d.right = c.right;
        if (d.bottom > c.bottom) d.bottom = c.bottom;
        if (d.left != 0 || d.top != 0 || d.right != c.right || d.bottom != c.bottom)
            IDirect3DDevice9_ColorFill(dev, fb, NULL, 0xff000000);   /* flip buffers keep nothing: bars every frame */
        int same = s.right - s.left == d.right - d.left && s.bottom - s.top == d.bottom - d.top;
        hr = IDirect3DDevice9_StretchRect(dev, bb, &s, fb, &d, same ? D3DTEXF_POINT : D3DTEXF_LINEAR);
        IDirect3DSurface9_Release(fb);
        if (SUCCEEDED(hr)) {
            g_inRuntimePresent++;   /* the runtime sets and restores viewport/render target inside: see d3d_runtime_call() */
            hr = IDirect3DSwapChain9_Present(sc, NULL, NULL, NULL, NULL, 0);
            g_inRuntimePresent--;
        }
        else { static int n; if (n++ < 10) slog("flip model: StretchRect into the flip chain failed (0x%lx)", hr); }
    }
    IDirect3DSurface9_Release(bb);
    if (SUCCEEDED(hr)) g_flipShown = 1;
    *out = hr;
    return 1;
}
/* Every Present of the game's frame goes through here. */
static HRESULT present_to(IDirect3DDevice9 *dev, const RECT *src, const RECT *dst, HWND w, const RGNDATA *rg) {
    HRESULT hr;
    if (flip_wanted(w) && flip_present(dev, src, dst, &hr)) return hr;
    return o_Present(dev, src, dst, w, rg);
}
/* [System] MaxFrameLatency on the game's 9Ex device (after CreateDevice and Reset). */
static void apply_frame_latency(IDirect3DDevice9 *dev) {
    static const GUID iid9ex = {0xb18b10ce, 0x2649, 0x405a, {0x87, 0x0f, 0x95, 0xf7, 0x77, 0xd4, 0x31, 0x3a}};
    if (cfg.frame_latency <= 0 || !g_exDevice) return;
    IDirect3DDevice9Ex *x = NULL;
    if (FAILED(IDirect3DDevice9_QueryInterface(dev, &iid9ex, (void **)&x)) || !x) return;
    UINT before = 0;
    IDirect3DDevice9Ex_GetMaximumFrameLatency(x, &before);
    HRESULT hr = IDirect3DDevice9Ex_SetMaximumFrameLatency(x, (UINT)cfg.frame_latency);
    static int logged;
    if (logged++ < 5) slog("MaxFrameLatency: %u -> %d (0x%lx)", before, cfg.frame_latency, hr);
    IDirect3DDevice9Ex_Release(x);
}

static HRESULT present_game(IDirect3DDevice9 *dev, const RECT *src, const RECT *dst, HWND w, const RGNDATA *rg);
static HRESULT WINAPI h_Present(IDirect3DDevice9 *dev, const RECT *src, const RECT *dst, HWND w, const RGNDATA *rg) {
    if (dev != g_dev) return o_Present(dev, src, dst, w, rg);
    HRESULT hr = present_game(dev, src, dst, w, rg);
    return g_exDevice ? ex_present_result(hr) : hr;
}
static HRESULT present_game(IDirect3DDevice9 *dev, const RECT *src, const RECT *dst, HWND w, const RGNDATA *rg) {
    RECT d;
    poll_clip();   /* before the load-screen skip: the window can get focus while loading */
    if (loading_skip_present()) return D3D_OK;
    msgpage_centre();
    orderbox_centre();
    slideouts_to_edge();
    if (g_presents < 3) {
        slog("Present #%u hwnd=%p", g_presents, (void *)w);
        log_rect("src", src); log_rect("dst", dst);
        if (g_presents == 0) log_kernel_size("first Present");
    }
    g_presents++;
    RECT ssr, *ssp = NULL;
    /* Another runtime (DXVK) + scaled output + pillarbox: bars go into the backbuffer, Present covers the window. */
    int fullWin = g_altD3d9 && !cfg.widescreen && cfg.pillarbox && (!w || w == g_hwnd);
    if (ws_on() && ss_downsample(dev, &ssr, fullWin)) ssp = &ssr;
    /* [Screenshot]: the frame as shown, before any Present (the flip chain's buffers are never read) */
    shot_frame(dev, ssp ? g_ssImg : NULL);
    if (ws_on() && !cfg.widescreen) {
        /* Scaled output: real backbuffer has the game's aspect; present it centred (1:1 when it matches the height). */
        if (fullWin && ssp && g_ssWindowShaped) {
            HRESULT hr = present_to(dev, ssp, NULL, w, rg);
            ss_restore(dev, ssp);
            return hr;
        }
        alt_gdi_note();
        HRESULT hr = (cfg.pillarbox && dest_rect(&d)) ? present_to(dev, ssp, &d, w, rg) : present_to(dev, ssp, NULL, w, rg);
        if (ssp) ss_restore(dev, ssp);
        return hr;
    }
    if (ws_on()) {
        /* Backbuffer == window size: present the whole thing 1:1, then reset the side areas for the next frame. */
        HRESULT hr = present_to(dev, ssp, NULL, w, rg);
        if (ssp) ss_restore(dev, ssp);
        /* Only black out the sides after a frame that didn't clear them itself (periscope/TDC-type views). After a
           3D frame the next one clears them anyway; blacking them out there showed black bars for a frame whenever
           the following frame didn't redraw the sides (opening/closing the Esc dialog repeatedly, user report). */
        {
            static int last = -1; static unsigned runs;
            if (g_sidesCleared != last && runs < 40) {
                runs++;
                dlog("widescreen: frames %s the side areas themselves", g_sidesCleared ? "clear" : "don't clear (sides blacked out)");
            }
            last = g_sidesCleared;
        }
        if (!g_sidesCleared) ws_clear_sides(dev);
        g_sidesCleared = 0;
        return hr;
    }
    alt_gdi_note();
    /* Kernel.dll presents with explicit src = dst = (0,0,W,H); treat that like NULL. */
    int fullDst = !dst || (dst->left == 0 && dst->top == 0 && dst->right == g_bbW && dst->bottom == g_bbH);
    if (fullDst && (!w || w == g_hwnd) && cfg.pillarbox && dest_rect(&d))
        return present_to(dev, src, &d, w, rg);
    return present_to(dev, src, dst, w, rg);
}

static HRESULT (WINAPI *o_SetRenderTarget)(IDirect3DDevice9 *, DWORD, IDirect3DSurface9 *);
/* The d3d9 runtime's own calls to its public methods (return address inside its image): passed through untouched.
   The flip chain's Present (FlipModel) sets a 16x16 render target and viewport internally and then restores the
   device's viewport through SetViewport; mapping that already-real viewport again overflowed it to
   0x80000000 and the game's draws went nowhere (frozen picture, 2026-12-05; sh3diag frame capture).
   The return address alone isn't enough: with sh3diag (or another hooking plugin) chained over these methods, the
   caller Sh3Fix sees is that plugin's detour (2026-12-05: the fix didn't work in the game with sh3diag loaded). So
   everything during Sh3Fix's own flip-chain Present counts as the runtime too (g_inRuntimePresent). */
static UINT_PTR g_d3dLo, g_d3dHi;
static int d3d_runtime_call(void *ra) { return g_inRuntimePresent > 0 || ((UINT_PTR)ra >= g_d3dLo && (UINT_PTR)ra < g_d3dHi); }
static void d3d_runtime_range(void *method) {
    HMODULE m = NULL;
    if (g_d3dLo || !GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)method, &m) || !m) return;
    const IMAGE_NT_HEADERS *nt = (const IMAGE_NT_HEADERS *)((BYTE *)m + ((const IMAGE_DOS_HEADER *)m)->e_lfanew);
    g_d3dLo = (UINT_PTR)m; g_d3dHi = g_d3dLo + nt->OptionalHeader.SizeOfImage;
}

static HRESULT (WINAPI *o_SetSamplerState)(IDirect3DDevice9 *, DWORD, D3DSAMPLERSTATETYPE, DWORD);
static DWORD g_anisotropy;

static void init_anisotropy(IDirect3DDevice9 *dev) {
    g_anisotropy = 0;
    if (!cfg.anisotropic_filtering) return;
    D3DCAPS9 caps;
    if (FAILED(IDirect3DDevice9_GetDeviceCaps(dev, &caps)) ||
            !(caps.TextureFilterCaps & D3DPTFILTERCAPS_MINFANISOTROPIC) || caps.MaxAnisotropy < 2) {
        slog("anisotropic filtering: unavailable on this device");
        return;
    }
    DWORD requested = (DWORD)cfg.anisotropic_filtering;
    g_anisotropy = requested < caps.MaxAnisotropy ? requested : caps.MaxAnisotropy;
    slog("anisotropic filtering: up to %lux (requested %lux)", g_anisotropy, requested);
}

static HRESULT WINAPI h_SetSamplerState(IDirect3DDevice9 *dev, DWORD sampler, D3DSAMPLERSTATETYPE state, DWORD value) {
    /* Upgrade the game's linear minification on pixel samplers. D3D9 resets sampler state on Reset,
       so supply the degree with each upgrade instead of caching per-sampler state. */
    if (dev == g_dev && g_anisotropy && sampler < 16 && state == D3DSAMP_MINFILTER && value == D3DTEXF_LINEAR &&
            !d3d_runtime_call(__builtin_return_address(0)) &&
            SUCCEEDED(o_SetSamplerState(dev, sampler, D3DSAMP_MAXANISOTROPY, g_anisotropy))) {
        HRESULT hr = o_SetSamplerState(dev, sampler, state, D3DTEXF_ANISOTROPIC);
        if (SUCCEEDED(hr)) return hr;
    }
    return o_SetSamplerState(dev, sampler, state, value);
}

static HRESULT WINAPI h_SetRenderTarget(IDirect3DDevice9 *dev, DWORD i, IDirect3DSurface9 *s) {
    if (d3d_runtime_call(__builtin_return_address(0))) return o_SetRenderTarget(dev, i, s);
    if (dev == g_dev && i == 0) {
        g_rtIsBB = (s == g_bbSurf);
        /* Setting render target 0 also resets the viewport to the whole target, without a SetViewport call: on the
           backbuffer that is the full game viewport mapped to the full real one, elsewhere the game's own size.
           Particles drawn before the game's next SetViewport (after the sun probe or a reflection pass) need it. */
        g_vpScale = (g_rtIsBB && ws_on() && g_bbW > 0) ? (float)g_realW / (float)g_bbW : 1.0f;
    }
    return o_SetRenderTarget(dev, i, s);
}

/* Maps viewports to the real backbuffer when it differs from the game's size; logs each distinct game viewport (capped). */
static HRESULT WINAPI h_SetViewport(IDirect3DDevice9 *dev, const D3DVIEWPORT9 *v) {
    if (d3d_runtime_call(__builtin_return_address(0))) return o_SetViewport(dev, v);
    if (dev == g_dev && v && ws_on() && g_rtIsBB) {
        D3DVIEWPORT9 m;
        ws_map_viewport(v, &m);
        g_realVp = m;
        g_vpScale = v->Width > 0 ? (float)m.Width / (float)v->Width : 1.0f;
        static D3DVIEWPORT9 wseen[48]; static int nw;
        if (seen_first(wseen, &nw, 48, v, sizeof *v))
            dlog("ws viewport %lu,%lu %lux%lu -> %lu,%lu %lux%lu from %p", v->X, v->Y, v->Width, v->Height,
                 m.X, m.Y, m.Width, m.Height, __builtin_return_address(0));
        return o_SetViewport(dev, &m);
    }
    if (dev == g_dev && v) {
        g_realVp = *v;
        g_vpScale = 1.0f;
        static DWORD seen[32][4]; static int nseen;
        DWORD key[4] = {v->X, v->Y, v->Width, v->Height};
        if (seen_first(seen, &nseen, 32, key, sizeof key))
            dlog("SetViewport new #%d: X=%lu Y=%lu %lux%lu z=%.2f-%.2f from %p", nseen, v->X, v->Y, v->Width, v->Height,
                 v->MinZ, v->MaxZ, __builtin_return_address(0));
    }
    return o_SetViewport(dev, v);
}

static HRESULT (WINAPI *o_Reset)(IDirect3DDevice9 *, D3DPRESENT_PARAMETERS *);
static HRESULT WINAPI h_Reset(IDirect3DDevice9 *dev, D3DPRESENT_PARAMETERS *p) {
    UINT vw = 0, vh = 0;
    if (dev == g_dev && p) {
        log_pp("Reset in ", p);
        display_size(p);
        force_pp(p);
        ws_enter(p, &vw, &vh);
        log_pp("Reset fix", p);
        ss_release();                  /* D3DPOOL_DEFAULT surfaces must be gone before Reset */
        flip_release();                /* the flip chain too (drawing to one kept across Reset crashed) */
        post_device_lost(dev);
    }
    HRESULT hr = o_Reset(dev, p);
    if (dev == g_dev && p) {
        ws_leave(p, vw, vh, hr);
        slog("  Reset -> 0x%lx", hr);
        ws_refresh_bb(dev);
        if (SUCCEEDED(hr)) { apply_frame_latency(dev); particles_device_reset(dev); post_device_ready(dev); }
        repaint();
    }
    return hr;
}

typedef HRESULT (WINAPI *CreateDevice_t)(IDirect3D9 *, UINT, D3DDEVTYPE, HWND, DWORD, D3DPRESENT_PARAMETERS *, IDirect3DDevice9 **);
static CreateDevice_t o_CreateDevice, o_CreateDeviceEx;

/* [System] D3D9Ex. Kernel.dll gets a plain Direct3D object. When it calls CreateDevice, SH3Fix creates the game's
   device from a new IDirect3D9Ex object of the same runtime (same adapter numbering; IDirect3DDevice9Ex is
   an IDirect3DDevice9 to the game). The device keeps its own reference to that object. */
static const GUID k_IID_D3D9Ex = {0x02177241, 0x69fc, 0x400c, {0x8f, 0xf1, 0x93, 0xa4, 0x4d, 0xf6, 0x86, 0x1d}};
static int g_inExFallback;   /* our own CreateDevice call on the 9Ex object: create_device passes it straight through */
static int g_createThroughReShade;   /* keep device creation in ReShade's chain, including the plain fallback */
static IDirect3D9 *ex_fallback_object(IDirect3D9 *d3d) {
    if (!cfg.d3d9ex || g_createThroughReShade) return NULL;
    void *x = NULL;
    if (SUCCEEDED(d3d->lpVtbl->QueryInterface(d3d, &k_IID_D3D9Ex, &x)) && x) {
        ((IUnknown *)x)->lpVtbl->Release((IUnknown *)x);
        return NULL;   /* already 9Ex: the normal way */
    }
    HMODULE sys = GetModuleHandleA(real_d3d9_path());
    HRESULT (WINAPI *create)(UINT, IDirect3D9 **) =
        sys ? (HRESULT (WINAPI *)(UINT, IDirect3D9 **))pe_export(sys, "Direct3DCreate9Ex") : NULL;
    IDirect3D9 *ex = NULL;
    HRESULT hr = create ? create(D3D_SDK_VERSION, &ex) : E_NOINTERFACE;
    if (FAILED(hr) || !ex) {
        slog("D3D9Ex fallback: the game's Direct3D object is a plain one and Direct3DCreate9Ex failed (0x%lx): plain device", hr);
        return NULL;
    }
    slog("D3D9Ex: the game's device comes from a new IDirect3D9Ex object (the game's own Direct3D object is a plain one)");
    ex_hook_d3d(ex);
    return ex;
}
static HRESULT call_create(CreateDevice_t o, IDirect3D9 *d3d, IDirect3D9 *ex, UINT ad, D3DDEVTYPE type, HWND focus, DWORD beh,
                           D3DPRESENT_PARAMETERS *pp, IDirect3DDevice9 **out) {
    if (!ex) return o(d3d, ad, type, focus, beh, pp, out);
    g_inExFallback = 1;
    HRESULT hr = ex->lpVtbl->CreateDevice(ex, ad, type, focus, beh, pp, out);   /* through our hook: passed through */
    g_inExFallback = 0;
    return hr;
}

/* The game's device creation, through IDirect3D9::CreateDevice or (with [System] D3D9Ex) IDirect3D9Ex::CreateDevice */
static HRESULT create_device(CreateDevice_t o_CreateDevice, IDirect3D9 *d3d, UINT ad, D3DDEVTYPE type, HWND focus, DWORD beh,
                             D3DPRESENT_PARAMETERS *pp, IDirect3DDevice9 **out, void *ra) {
    if (g_inExFallback) return o_CreateDevice(d3d, ad, type, focus, beh, pp, out);
    int game = is_game_pp(focus, pp);
    UINT vw = 0, vh = 0;
    char caller[MAX_PATH + 32];
    mod_of((UINT_PTR)ra, caller, sizeof caller);
    if (!game) {   /* another user of d3d9 (an .act, the intro's video renderer): passed through, logged */
        static volatile LONG n;
        HRESULT hr = o_CreateDevice(d3d, ad, type, focus, beh, pp, out);
        if (InterlockedIncrement(&n) <= 32)
            slog("CreateDevice (not the game's) from %s on thread %lu%s: focus %p, window %p, %ux%u windowed=%d -> 0x%lx, device %p",
                 caller, GetCurrentThreadId(), thread_tag(), (void *)focus, pp ? (void *)pp->hDeviceWindow : NULL,
                 pp ? pp->BackBufferWidth : 0, pp ? pp->BackBufferHeight : 0, pp ? pp->Windowed : -1, hr,
                 SUCCEEDED(hr) && out ? (void *)*out : NULL);
        return hr;
    }
    if (game) {
        slog("CreateDevice (the game's) from %s on thread %lu%s", caller, GetCurrentThreadId(), thread_tag());
        log_pp("CreateDevice in ", pp);
        display_size(pp);
        force_pp(pp);
        ws_enter(pp, &vw, &vh);
        log_pp("CreateDevice fix", pp);
        post_device_gone();            /* what an earlier device left */
    }
    IDirect3D9 *ex = game ? ex_fallback_object(d3d) : NULL;
    HRESULT hr = call_create(o_CreateDevice, d3d, ex, ad, type, focus, beh, pp, out);
    if (game && FAILED(hr) && g_ssActive > 1) {
        slog("  CreateDevice failed (0x%lx) at %ux%u, retrying without supersampling", hr, pp->BackBufferWidth, pp->BackBufferHeight);
        pp->BackBufferWidth /= (UINT)g_ssActive; pp->BackBufferHeight /= (UINT)g_ssActive;
        g_ssActive = 1; cfg.supersample = 1;
        hr = call_create(o_CreateDevice, d3d, ex, ad, type, focus, beh, pp, out);
    }
    if (ex && FAILED(hr)) {   /* the 9Ex way failed: the game's own object, a plain device */
        slog("  D3D9Ex fallback: CreateDevice on the 9Ex object failed (0x%lx), using the game's plain object", hr);
        hr = o_CreateDevice(d3d, ad, type, focus, beh, pp, out);
    }
    if (ex) ex->lpVtbl->Release(ex);   /* a created device holds its own reference */
    if (game) {
        ws_leave(pp, vw, vh, hr);
        slog("  CreateDevice -> 0x%lx", hr);
        if (SUCCEEDED(hr) && out && *out) {
            g_dev = *out;
            InterlockedExchange(&g_bbW, (LONG)pp->BackBufferWidth);
            InterlockedExchange(&g_bbH, (LONG)pp->BackBufferHeight);
            if (!o_Present) {   /* method code is shared by all devices: hook once */
                d3d_runtime_range((*(void ***)*out)[47]);
                void **vt = *(void ***)*out;
                MH_CreateHook(vt[17], (void *)h_Present, (void **)&o_Present);
                MH_CreateHook(vt[16], (void *)h_Reset, (void **)&o_Reset);
                MH_CreateHook(vt[47], (void *)h_SetViewport, (void **)&o_SetViewport);
                MH_CreateHook(vt[37], (void *)h_SetRenderTarget, (void **)&o_SetRenderTarget);
                MH_CreateHook(vt[43], (void *)h_Clear, (void **)&o_Clear);
                if (cfg.anisotropic_filtering) {
                    MH_STATUS s = MH_CreateHook((void *)(*out)->lpVtbl->SetSamplerState,
                                               (void *)h_SetSamplerState, (void **)&o_SetSamplerState);
                    slog("  SetSamplerState hook: %s", MH_StatusToString(s));
                }
                loadscreen_hook_device(vt);
                sun_hook_device(vt);
                particles_hook_device(vt);
                soft_hook_device(vt);
                reflection_hook();
                slog("  device hooks: %s", MH_StatusToString(MH_EnableHook(MH_ALL_HOOKS)));
            }
            if (o_SetSamplerState) init_anisotropy(*out);
            particles_device_reset(*out);
            ex_device_created(*out, *(void ***)*out);
            apply_frame_latency(*out);
            if (cfg.flip_model && !g_exDevice) slog("flip model: off (not a 9Ex device)");
            ws_refresh_bb(*out);
            post_device_ready(*out);
            repaint();
        }
        log_kernel_size("after CreateDevice");
    }
    return hr;
}
static HRESULT WINAPI h_CreateDevice(IDirect3D9 *d3d, UINT ad, D3DDEVTYPE type, HWND focus, DWORD beh,
                                     D3DPRESENT_PARAMETERS *pp, IDirect3DDevice9 **out) {
    return create_device(o_CreateDevice, d3d, ad, type, focus, beh, pp, out, __builtin_return_address(0));
}
static HRESULT WINAPI h_CreateDeviceEx(IDirect3D9 *d3d, UINT ad, D3DDEVTYPE type, HWND focus, DWORD beh,
                                       D3DPRESENT_PARAMETERS *pp, IDirect3DDevice9 **out) {
    return create_device(o_CreateDeviceEx, d3d, ad, type, focus, beh, pp, out, __builtin_return_address(0));
}

/* [System] D3D9Ex: the IDirect3D9Ex object ex_fallback_object made. Its CreateDevice (slot 16, the plain method) may
   be other code than the plain object's, which hook_system_d3d9 hooked. */
void ex_hook_d3d(void *ex) {
    static int done;
    if (done++) return;
    void *m = (*(void ***)ex)[16];
    MH_STATUS s = MH_CreateHook(m, (void *)h_CreateDeviceEx, (void **)&o_CreateDeviceEx);
    if (s == MH_ERROR_ALREADY_CREATED) slog("D3D9Ex: IDirect3D9Ex::CreateDevice is the plain object's code (already hooked)");
    else slog("D3D9Ex: hook IDirect3D9Ex::CreateDevice: %s / %s", MH_StatusToString(s), MH_StatusToString(MH_EnableHook(MH_ALL_HOOKS)));
}

/* Once per process. Any thread may call Direct3DCreate9. Install the hook using the object the proxy will return,
   and give other callers time for setup to finish before they can use CreateDevice. */
static volatile LONG g_hsDone, g_hsOwner;
void sh3fix_d3d9_ready(IDirect3D9 *d3d, const char *path, int through_reshade) {
    if (g_hsDone) return;
    LONG me = (LONG)GetCurrentThreadId();
    if (g_hsOwner == me) return;
    if (InterlockedCompareExchange(&g_hsOwner, me, 0) == 0) {
        g_createThroughReShade = through_reshade;
        MH_STATUS s = MH_CreateHook((void *)d3d->lpVtbl->CreateDevice, (void *)h_CreateDevice, (void **)&o_CreateDevice);
        slog("hook IDirect3D9::CreateDevice (%s): %s / %s", path, MH_StatusToString(s), MH_StatusToString(MH_EnableHook(MH_ALL_HOOKS)));
        InterlockedExchange(&g_hsDone, 1);
        return;
    }
    for (int i = 0; i < 5000 && !g_hsDone; i++) Sleep(1);
    if (!g_hsDone) slog("Direct3DCreate9 on thread %lu: waited 5 s for the d3d9 hook set-up on thread %ld, going on without it",
                        GetCurrentThreadId(), g_hsOwner);
}
