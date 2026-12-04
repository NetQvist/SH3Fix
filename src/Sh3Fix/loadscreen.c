// loadscreen.c - loading-screen refit ([LoadScreens]), own implementation of the SH3 Enhancer behaviour documented
// in docs/patches/sh3enhancer.md ("Internals").
// Loading screens are 4:3 images drawn with their own projection matrix. The reference matrix is the first
// projection set while stream 0 has stride 0 (nothing bound yet); that and every later identical projection is
// rescaled and shifted so the picture fills the screen and lines up with the progress bar:
// _11 *= sx, _22 *= sy, _41 = tx, _42 = ty (maxscale: sx = W/1024, sy = H/768).
#include "sh3fix.h"

static UINT g_stride0;
static int g_lsHave;
static D3DMATRIX g_lsRef;

static HRESULT (WINAPI *o_SetStreamSource)(IDirect3DDevice9 *, UINT, IDirect3DVertexBuffer9 *, UINT, UINT);
static HRESULT WINAPI h_SetStreamSource(IDirect3DDevice9 *dev, UINT n, IDirect3DVertexBuffer9 *vb, UINT off, UINT stride) {
    if (dev == g_dev && n == 0) g_stride0 = stride;
    return o_SetStreamSource(dev, n, vb, off, stride);
}

static HRESULT (WINAPI *o_SetTransform)(IDirect3DDevice9 *, D3DTRANSFORMSTATETYPE, const D3DMATRIX *);
static HRESULT WINAPI h_SetTransform(IDirect3DDevice9 *dev, D3DTRANSFORMSTATETYPE t, const D3DMATRIX *m) {
    if (dev != g_dev || t != D3DTS_PROJECTION || !m) return o_SetTransform(dev, t, m);
    if (!g_lsHave) {
        if (g_stride0 != 0) return o_SetTransform(dev, t, m);
        g_lsRef = *m;
        g_lsHave = 1;
        slog("loading screen: reference projection _11=%.4f _22=%.4f _41=%.4f _42=%.4f", m->_11, m->_22, m->_41, m->_42);
    } else if (memcmp(m, &g_lsRef, sizeof *m)) return o_SetTransform(dev, t, m);
    D3DMATRIX f = *m;
    float sx = cfg.ls_sx, sy = cfg.ls_sy;
    if (cfg.ls_maxscale && g_bbW > 0) { sx = (float)g_bbW / 1024.0f; sy = (float)g_bbH / 768.0f; }
    f._11 *= sx; f._22 *= sy; f._41 = cfg.ls_tx; f._42 = cfg.ls_ty;
    static int logged;
    if (!logged++) slog("loading screen: refit sx=%.4f sy=%.4f tx=%.4f ty=%.4f", sx, sy, cfg.ls_tx, cfg.ls_ty);
    return o_SetTransform(dev, t, &f);
}

/* Device method hooks (called once from device.c's CreateDevice hook, before MH_EnableHook). */
void loadscreen_hook_device(void **vt) {
    if (!cfg.ls_enabled) return;
    MH_CreateHook(vt[100], (void *)h_SetStreamSource, (void **)&o_SetStreamSource);
    MH_CreateHook(vt[44], (void *)h_SetTransform, (void **)&o_SetTransform);
    slog("  loading-screen refit hooks created");
}
