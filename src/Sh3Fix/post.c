// post.c - [PostProcess]: full-screen passes on the 3D view, before the interface is drawn, and the readable depth
// buffer they and softpart.c use. Shaders: src/shaders/post.hlsl (compiled into post_shaders.h).
//
// Antialiasing, Sharpen   sh3.exe!SH3_MAIN_VIEW draws the whole main view (scene, sun, fade) and returns before the
//                         interface is drawn. Afterwards the view's rectangle is copied out of the backbuffer, smoothed
//                         and/or sharpened, and drawn back. Text and instruments are never touched.
// AmbientOcclusion        runs inside that view, when Kernel's sCamera::Render calls RenderTransparentFaces(-1e8f): the
//                         opaque objects are drawn then, smoke and other sorted faces are not, so smoke isn't shaded.
//                         A view at the waterline is drawn in two passes with a depth clear in between; each pass then
//                         gets its own shading from its own depth.
// Depth                   the game's depth buffer (made with the device) is replaced by an INTZ texture, the format
//                         that shaders can read. It is let go before Reset and made again afterwards.
// The game and Kernel cache device state, so every pass puts all of it back (state block, render target, depth surface).
#include "sh3fix.h"
#include "post_shaders.h"

#define PO_INTZ ((D3DFORMAT)MAKEFOURCC('I', 'N', 'T', 'Z'))
enum { PO_SMOOTH, PO_SHARPEN, PO_AO, PO_AOBLEND, PO_NSHADERS };
static const DWORD *const k_poCode[PO_NSHADERS] = {k_ps_smooth, k_ps_sharpen, k_ps_ao, k_ps_aoblend};
static IDirect3DPixelShader9 *g_poShader[PO_NSHADERS];
static IDirect3DTexture9 *g_poCopy, *g_poTmp, *g_poAoTex;      /* backbuffer copy, between smoothing and sharpening, raw AO */
static IDirect3DStateBlock9 *g_poState;
static IDirect3DSurface9 *g_poOldDepth;                        /* the depth buffer the device was created with */
IDirect3DTexture9 *g_poDepthTex;
IDirect3DSurface9 *g_poDepthSurf;
static UINT g_poW, g_poH;                                      /* backbuffer size the textures are made for */
static int g_poOff, g_poAoOff;                                 /* given up after an error, until the next device reset */
int g_poInView;                                                /* inside SH3_MAIN_VIEW */
static unsigned g_poRuns, g_poAoRuns;

static int po_wants_depth(void) { return cfg.pp_ao > 0.0f || cfg.pp_soft > 0.0f; }
static int po_wants_view(void) { return cfg.pp_aa || cfg.pp_sharpen > 0.0f; }

#define PO_RELEASE(p) do { if (p) { IUnknown *u_ = (IUnknown *)(p); (p) = NULL; u_->lpVtbl->Release(u_); } } while (0)

/* Before Reset (default-pool resources must be gone) and when a device goes. */
void post_device_lost(IDirect3DDevice9 *dev) {
    PO_RELEASE(g_poState);
    PO_RELEASE(g_poCopy); PO_RELEASE(g_poTmp); PO_RELEASE(g_poAoTex);
    if (g_poDepthSurf) {
        IDirect3DSurface9 *cur = NULL;
        IDirect3DDevice9_GetDepthStencilSurface(dev, &cur);
        if (cur == g_poDepthSurf) IDirect3DDevice9_SetDepthStencilSurface(dev, g_poOldDepth);
        PO_RELEASE(cur);
    }
    PO_RELEASE(g_poOldDepth);
    PO_RELEASE(g_poDepthSurf); PO_RELEASE(g_poDepthTex);
}

/* Before the game makes another device: everything of the old one, shaders included. What is held here keeps the old
   device alive, so g_dev is still valid when there is a depth buffer to put back. */
void post_device_gone(void) {
    if (g_poDepthSurf || g_poState || g_poCopy || g_poAoTex) post_device_lost(g_dev);
    for (int i = 0; i < PO_NSHADERS; i++) PO_RELEASE(g_poShader[i]);
    soft_device_gone();
}

/* After CreateDevice and after a successful Reset: the device has its own depth buffer; put the readable one in. */
void post_device_ready(IDirect3DDevice9 *dev) {
    g_poOff = g_poAoOff = 0;
    if (!po_wants_depth()) return;
    IDirect3DSurface9 *ds = NULL;
    D3DSURFACE_DESC dd;
    if (FAILED(IDirect3DDevice9_GetDepthStencilSurface(dev, &ds)) || !ds) { slog("PostProcess: the device has no depth buffer"); return; }
    IDirect3DSurface9_GetDesc(ds, &dd);
    HRESULT hr = E_FAIL;
    if (dd.MultiSampleType == D3DMULTISAMPLE_NONE)
        hr = IDirect3DDevice9_CreateTexture(dev, dd.Width, dd.Height, 1, D3DUSAGE_DEPTHSTENCIL, PO_INTZ, D3DPOOL_DEFAULT, &g_poDepthTex, NULL);
    if (SUCCEEDED(hr)) hr = IDirect3DTexture9_GetSurfaceLevel(g_poDepthTex, 0, &g_poDepthSurf);
    if (SUCCEEDED(hr)) hr = IDirect3DDevice9_SetDepthStencilSurface(dev, g_poDepthSurf);
    if (FAILED(hr)) {
        slog("PostProcess: no readable depth buffer (0x%lx, multisampling %d): SoftParticles and AmbientOcclusion off", hr, dd.MultiSampleType);
        PO_RELEASE(g_poDepthSurf); PO_RELEASE(g_poDepthTex); PO_RELEASE(ds);
        return;
    }
    g_poOldDepth = ds;
    IDirect3DDevice9_Clear(dev, 0, NULL, D3DCLEAR_ZBUFFER | D3DCLEAR_STENCIL, 0, 1.0f, 0);
    slog("PostProcess: readable depth buffer (INTZ) %ux%u in place of format %d", dd.Width, dd.Height, dd.Format);
}

static int po_texture(IDirect3DDevice9 *dev, IDirect3DTexture9 **t, UINT w, UINT h, D3DFORMAT f) {
    if (*t) return 1;
    HRESULT hr = IDirect3DDevice9_CreateTexture(dev, w, h, 1, D3DUSAGE_RENDERTARGET, f, D3DPOOL_DEFAULT, t, NULL);
    if (FAILED(hr)) { *t = NULL; slog("PostProcess: no %ux%u texture (0x%lx)", w, h, hr); return 0; }
    return 1;
}
static int po_shader(IDirect3DDevice9 *dev, int i) {
    if (g_poShader[i]) return 1;
    HRESULT hr = IDirect3DDevice9_CreatePixelShader(dev, k_poCode[i], &g_poShader[i]);
    if (FAILED(hr)) { g_poShader[i] = NULL; slog("PostProcess: shader %d refused (0x%lx)", i, hr); return 0; }
    return 1;
}

/* What a pass works on: the backbuffer and the view's rectangle in it. */
typedef struct {
    IDirect3DSurface9 *bb, *ds;
    D3DSURFACE_DESC d;
    D3DVIEWPORT9 vp;
    D3DMATRIX proj;
    int ownScene;
} PoPass;

/* 0 = not drawing into the backbuffer (or something is missing): nothing was changed. */
static int po_begin(IDirect3DDevice9 *dev, PoPass *p) {
    memset(p, 0, sizeof *p);
    if (FAILED(IDirect3DDevice9_GetRenderTarget(dev, 0, &p->bb)) || !p->bb) return 0;
    if (p->bb != g_bbSurf || FAILED(IDirect3DSurface9_GetDesc(p->bb, &p->d)) || p->d.MultiSampleType != D3DMULTISAMPLE_NONE ||
        FAILED(IDirect3DDevice9_GetViewport(dev, &p->vp)) || p->vp.Width < 16 || p->vp.Height < 16 ||
        p->vp.X + p->vp.Width > p->d.Width || p->vp.Y + p->vp.Height > p->d.Height) {
        PO_RELEASE(p->bb);
        return 0;
    }
    if (g_poW != p->d.Width || g_poH != p->d.Height) {
        PO_RELEASE(g_poCopy); PO_RELEASE(g_poTmp); PO_RELEASE(g_poAoTex);
        g_poW = p->d.Width; g_poH = p->d.Height;
    }
    g_inRuntimePresent++;   /* SH3Fix's own device hooks pass these calls through */
    if (g_poState ? FAILED(IDirect3DStateBlock9_Capture(g_poState)) : FAILED(IDirect3DDevice9_CreateStateBlock(dev, D3DSBT_ALL, &g_poState))) {
        slog("PostProcess: no state block");
        g_inRuntimePresent--;
        PO_RELEASE(p->bb);
        return 0;
    }
    IDirect3DDevice9_GetTransform(dev, D3DTS_PROJECTION, &p->proj);
    IDirect3DDevice9_GetDepthStencilSurface(dev, &p->ds);
    p->ownScene = SUCCEEDED(IDirect3DDevice9_BeginScene(dev));   /* normally refused: the game's scene is open */
    IDirect3DDevice9_SetDepthStencilSurface(dev, NULL);          /* read by the shaders, so it can't stay bound */

    static const DWORD rs[][2] = {
        {D3DRS_ZENABLE, 0}, {D3DRS_ZWRITEENABLE, 0}, {D3DRS_ALPHATESTENABLE, 0}, {D3DRS_ALPHABLENDENABLE, 0},
        {D3DRS_SEPARATEALPHABLENDENABLE, 0}, {D3DRS_BLENDOP, D3DBLENDOP_ADD}, {D3DRS_CULLMODE, D3DCULL_NONE},
        {D3DRS_FILLMODE, D3DFILL_SOLID}, {D3DRS_FOGENABLE, 0}, {D3DRS_STENCILENABLE, 0}, {D3DRS_SCISSORTESTENABLE, 0},
        {D3DRS_CLIPPLANEENABLE, 0}, {D3DRS_SRGBWRITEENABLE, 0}, {D3DRS_WRAP0, 0},
        {D3DRS_COLORWRITEENABLE, D3DCOLORWRITEENABLE_RED | D3DCOLORWRITEENABLE_GREEN | D3DCOLORWRITEENABLE_BLUE}};
    for (size_t i = 0; i < sizeof rs / sizeof rs[0]; i++) IDirect3DDevice9_SetRenderState(dev, (D3DRENDERSTATETYPE)rs[i][0], rs[i][1]);
    for (DWORD s = 0; s < 3; s++) {
        DWORD f = s == 0 ? D3DTEXF_LINEAR : D3DTEXF_POINT;
        IDirect3DDevice9_SetTexture(dev, s, NULL);
        IDirect3DDevice9_SetSamplerState(dev, s, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
        IDirect3DDevice9_SetSamplerState(dev, s, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
        IDirect3DDevice9_SetSamplerState(dev, s, D3DSAMP_MINFILTER, f);
        IDirect3DDevice9_SetSamplerState(dev, s, D3DSAMP_MAGFILTER, f);
        IDirect3DDevice9_SetSamplerState(dev, s, D3DSAMP_MIPFILTER, D3DTEXF_NONE);
        IDirect3DDevice9_SetSamplerState(dev, s, D3DSAMP_MIPMAPLODBIAS, 0);
        IDirect3DDevice9_SetSamplerState(dev, s, D3DSAMP_MAXMIPLEVEL, 0);
        IDirect3DDevice9_SetSamplerState(dev, s, D3DSAMP_SRGBTEXTURE, 0);
    }
    IDirect3DDevice9_SetVertexShader(dev, NULL);
    IDirect3DDevice9_SetFVF(dev, D3DFVF_XYZRHW);
    return 1;
}

static void po_end(IDirect3DDevice9 *dev, PoPass *p) {
    for (DWORD s = 0; s < 3; s++) IDirect3DDevice9_SetTexture(dev, s, NULL);
    IDirect3DDevice9_SetRenderTarget(dev, 0, p->bb);
    IDirect3DDevice9_SetDepthStencilSurface(dev, p->ds);
    IDirect3DStateBlock9_Apply(g_poState);                  /* also the viewport SetRenderTarget reset */
    if (p->ownScene) IDirect3DDevice9_EndScene(dev);
    g_inRuntimePresent--;
    PO_RELEASE(p->ds); PO_RELEASE(p->bb);
}

/* One full-view pass into rt (scale: target pixels per 'div' full-size pixels). */
static HRESULT po_draw(IDirect3DDevice9 *dev, const PoPass *p, IDirect3DSurface9 *rt, int shader, UINT div, float strength, float step) {
    const D3DVIEWPORT9 *v = &p->vp;
    HRESULT hr = IDirect3DDevice9_SetRenderTarget(dev, 0, rt);
    if (FAILED(hr)) return hr;
    float x0 = (float)(v->X / div), y0 = (float)(v->Y / div);
    float x1 = (float)((v->X + v->Width + div - 1) / div), y1 = (float)((v->Y + v->Height + div - 1) / div);
    float c[6][4] = {{1.0f / p->d.Width, 1.0f / p->d.Height, strength, step},
                     {(float)v->X, (float)v->Y, (float)(v->X + v->Width - 1), (float)(v->Y + v->Height - 1)},
                     {0}, {0}, {(float)v->X, (float)v->Y, 2.0f / v->Width, 2.0f / v->Height}, {0}};
    post_depth_constants(&p->proj, c[2], c[5]);
    c[3][0] = cfg.pp_ao_radius * 0.1f;                      /* metres -> world units (1 unit = 10 m) */
    c[3][1] = cfg.pp_ao; c[3][2] = 20.0f; c[3][3] = 60.0f;  /* fades out between 200 and 600 m */
    IDirect3DDevice9_SetPixelShaderConstantF(dev, 0, &c[0][0], 6);
    IDirect3DDevice9_SetPixelShader(dev, g_poShader[shader]);
    const float q[4][4] = {{x0 - 0.5f, y0 - 0.5f, 0, 1}, {x1 - 0.5f, y0 - 0.5f, 0, 1}, {x0 - 0.5f, y1 - 0.5f, 0, 1}, {x1 - 0.5f, y1 - 0.5f, 0, 1}};
    return IDirect3DDevice9_DrawPrimitiveUP(dev, D3DPT_TRIANGLESTRIP, 2, q, sizeof q[0]);
}
/* Shader constants for view z from depth: z = y / (depth - x), zw = 1/_11, 1/_22; centre = _31, _32. */
void post_depth_constants(const D3DMATRIX *m, float zc[4], float centre[4]) {
    zc[0] = m->_33; zc[1] = m->_43;
    zc[2] = m->_11 != 0.0f ? 1.0f / m->_11 : 1.0f; zc[3] = m->_22 != 0.0f ? 1.0f / m->_22 : 1.0f;
    if (centre) { centre[0] = m->_31; centre[1] = m->_32; }
}
static IDirect3DSurface9 *po_level(IDirect3DTexture9 *t) {   /* pointer for immediate use: the texture keeps it */
    IDirect3DSurface9 *s = NULL;
    if (t && SUCCEEDED(IDirect3DTexture9_GetSurfaceLevel(t, 0, &s)) && s) IDirect3DSurface9_Release(s);
    return s;
}

/* Edge smoothing and sharpening of the finished view. */
int post_view(IDirect3DDevice9 *dev) {
    if (!po_wants_view() || g_poOff || !dev) return 0;
    PoPass p;
    if (!po_begin(dev, &p)) return 0;
    int aa = cfg.pp_aa, sh = cfg.pp_sharpen > 0.0f;
    float px = (float)post_supersample();                   /* sharpen at the scale of the picture as shown */
    RECT r = {(LONG)p.vp.X, (LONG)p.vp.Y, (LONG)(p.vp.X + p.vp.Width), (LONG)(p.vp.Y + p.vp.Height)};
    int ok = (!aa || po_shader(dev, PO_SMOOTH)) && (!sh || po_shader(dev, PO_SHARPEN)) &&
             po_texture(dev, &g_poCopy, p.d.Width, p.d.Height, p.d.Format) &&
             (!(aa && sh) || po_texture(dev, &g_poTmp, p.d.Width, p.d.Height, p.d.Format));
    HRESULT hr = ok ? IDirect3DDevice9_StretchRect(dev, p.bb, &r, po_level(g_poCopy), &r, D3DTEXF_NONE) : E_FAIL;
    if (SUCCEEDED(hr)) hr = IDirect3DDevice9_SetTexture(dev, 0, (IDirect3DBaseTexture9 *)g_poCopy);
    if (SUCCEEDED(hr) && aa) hr = po_draw(dev, &p, sh ? po_level(g_poTmp) : p.bb, PO_SMOOTH, 1, 0, 1);
    if (SUCCEEDED(hr) && sh) {
        IDirect3DDevice9_SetTexture(dev, 0, NULL);
        IDirect3DDevice9_SetRenderTarget(dev, 0, p.bb);     /* g_poTmp no longer the target before it is read */
        IDirect3DDevice9_SetTexture(dev, 0, (IDirect3DBaseTexture9 *)(aa ? g_poTmp : g_poCopy));
        hr = po_draw(dev, &p, p.bb, PO_SHARPEN, 1, cfg.pp_sharpen, px);
    }
    po_end(dev, &p);
    if (FAILED(hr)) { g_poOff = 1; slog("PostProcess: the view pass failed (0x%lx), off", hr); return 0; }
    if (!g_poRuns++)
        slog("PostProcess: view %lux%lu at %lu,%lu, edge smoothing %s, sharpening %.2f", p.vp.Width, p.vp.Height, p.vp.X, p.vp.Y,
             aa ? "on" : "off", cfg.pp_sharpen);
    return 1;
}

/* Contact shading of the opaque scene drawn so far. */
int post_ao(IDirect3DDevice9 *dev) {
    if (!(cfg.pp_ao > 0.0f) || g_poAoOff || !g_poDepthTex || !dev) return 0;
    PoPass p;
    if (!po_begin(dev, &p)) return 0;
    if (p.ds != g_poDepthSurf || p.proj._34 != 1.0f || p.vp.MinZ != 0.0f || p.vp.MaxZ != 1.0f) { po_end(dev, &p); return 0; }
    HRESULT hr = po_shader(dev, PO_AO) && po_shader(dev, PO_AOBLEND) &&
                 po_texture(dev, &g_poAoTex, (p.d.Width + 1) / 2, (p.d.Height + 1) / 2, D3DFMT_A8R8G8B8) ? D3D_OK : E_FAIL;
    if (SUCCEEDED(hr)) hr = IDirect3DDevice9_SetTexture(dev, 1, (IDirect3DBaseTexture9 *)g_poDepthTex);
    if (SUCCEEDED(hr)) hr = po_draw(dev, &p, po_level(g_poAoTex), PO_AO, 2, 0, 2);
    if (SUCCEEDED(hr)) {
        IDirect3DDevice9_SetRenderTarget(dev, 0, p.bb);
        IDirect3DDevice9_SetTexture(dev, 2, (IDirect3DBaseTexture9 *)g_poAoTex);
        IDirect3DDevice9_SetRenderState(dev, D3DRS_ALPHABLENDENABLE, 1);
        IDirect3DDevice9_SetRenderState(dev, D3DRS_SRCBLEND, D3DBLEND_ZERO);
        IDirect3DDevice9_SetRenderState(dev, D3DRS_DESTBLEND, D3DBLEND_SRCCOLOR);
        hr = po_draw(dev, &p, p.bb, PO_AOBLEND, 1, 0, 2);
    }
    po_end(dev, &p);
    if (FAILED(hr)) { g_poAoOff = 1; slog("PostProcess: the contact shading pass failed (0x%lx), off", hr); return 0; }
    if (!g_poAoRuns++)
        slog("PostProcess: contact shading on, view %lux%lu, strength %.2f, radius %.1f m, projection z %g / %g", p.vp.Width, p.vp.Height,
             cfg.pp_ao, cfg.pp_ao_radius, p.proj._33, p.proj._43);
    return 1;
}

/* ---------- game hooks ---------- */
static void (__thiscall *o_MainView)(void *);
static void __fastcall h_MainView(void *self, void *edx) {
    (void)edx;
    g_poInView++;
    o_MainView(self);
    g_poInView--;
    if (!g_poInView) post_view(g_dev);
}
static void (__thiscall *o_TransparentFaces)(void *, float);
static void __fastcall h_TransparentFaces(void *self, void *edx, float minZ) {
    (void)edx;
    if (g_poInView && minZ < -1e7f) post_ao(g_dev);         /* sCamera::Render's closing call; others give a real depth */
    o_TransparentFaces(self, minZ);
}
void install_post_hooks(void) {
    if (!po_wants_view() && !po_wants_depth()) return;
    static const BYTE pro[] = {0xa0, 0x88, 0x68, 0x56, 0x00, 0x81, 0xec, 0x38, 0x01, 0x00, 0x00, 0xa8, 0x01, 0x56, 0x8b, 0xf1};
    if (!hook_checked("PostProcess: main view sh3.exe!0x004d90f0", (void *)SH3_MAIN_VIEW, pro, sizeof pro, 0, NULL, 0, (void *)h_MainView, &o_MainView))
        return;
    if (cfg.pp_ao > 0.0f && g_kernel)
        slog("PostProcess: sCamera::RenderTransparentFaces hook %s",
             MH_StatusToString(hook_export((HMODULE)g_kernel, "?RenderTransparentFaces@sCamera@@QAEXM@Z", (void *)h_TransparentFaces, &o_TransparentFaces)));
}
void post_report(void) {
    if (po_wants_view() || po_wants_depth()) slog("PostProcess: %u views processed, %u contact shading passes", g_poRuns, g_poAoRuns);
    soft_report();
}
