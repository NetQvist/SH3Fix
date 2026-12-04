// sun.c - the sun with a real backbuffer bigger or wider than the game's size:
//  - glare probe copy (FixSunGlareProbe) and its pixel count (SunGlareCountScale): any output scaling/widescreen;
//  - halo position and the alpha marker the probe reads (FixSunHalo): widescreen.
// See docs/display.md ("Sun glare and halo") and docs/sh3fix.md.
#include "sh3fix.h"

int g_probeRemapped;

/* Sun halo: sh3.exe!SH3_SUN_HALO (thiscall(glare, sCamera *), called after the glare probe 0x00503ce0) projects the
   sun with sCamera::ProjectToViewport (widened projection terms +0xf0/+0xf4, so the position is right) and draws the
   halo quad with Kernel's 2D sCamera::DrawPrimitive. That converts pixels back to camera space with the stored tanX,
   which we keep unwidened, so the halo lands in the centred 16:9 region at 1/k of the sun's offset. While it runs,
   give the camera its widened tanX; the halo then sits on the sun at the same size.
   SunHaloStrength: the function multiplies SunHaloColor by the strength at glare+GLARE_STRENGTH (and skips the halo
   below 0.05, sh3.exe!0x0051ffa8); scale it for this call only, since 0x00503ce0 eases the stored value each frame. */
static void (__thiscall *o_SunHalo)(void *, void *);
static void sun_halo_call(void *self, void *cam) {
    float m = cfg.sun_halo_strength;
    if (m == 1.0f || !self) { o_SunHalo(self, cam); return; }
    float *s = &FIELD(self, GLARE_STRENGTH, float), keep = *s;
    *s = keep * m;
    o_SunHalo(self, cam);
    *s = keep;
}
static void __fastcall h_SunHalo(void *self, void *edx, void *cam) {
    (void)edx;
    float k = cfg.widescreen && cfg.fix_sun_halo && cam ? wide_cam_k(cam) : 1.0f;
    if (k == 1.0f) { sun_halo_call(self, cam); return; }
    float *t = &FIELD(cam, CAM_TANX, float), keep = *t;
    float *a = &FIELD(cam, CAM_PIXASPECT, float), keepA = *a;
    *t = keep * k;
    /* The halo quad's y offsets are scaled by the pixel aspect. With CorrectAspect a game pixel is k times wider
       than tall on screen (2D path: tanX widened, tanY not), so give it pa·k to keep the halo round. */
    if (cfg.correct_aspect) *a = keepA * k;
    sun_halo_call(self, cam);
    *t = keep;
    *a = keepA;
}

/* Sun alpha marker: EnvSim.act ENVSIM_SUN_MARKER (thiscall(sun, sCamera *)) projects the sun with ProjectToViewport
   and draws a 40x40 alpha-only (alpha 0) DrawBitmap there, marking "sun visible" in the backbuffer alpha that the
   glare probe later reads. Same 2D path as the halo, so off-centre it lands at 1/k of the sun's offset and the probe
   finds no sun. Same fix. Hooked at device creation (all .act files are loaded by then).
   It is a virtual method (vtable entry at EnvSim+0x1965c) with THREE stack arguments (ends in `ret 0xc`); only the
   first (the camera) is used. A one-argument detour unbalanced the stack and crashed in free camera (2026-12-04). */
static void (__thiscall *o_SunMarker)(void *, void *, void *, void *);
static void __fastcall h_SunMarker(void *self, void *edx, void *cam, void *a2, void *a3) {
    (void)edx;
    float k = cam ? wide_cam_k(cam) : 1.0f;
    if (k == 1.0f) { o_SunMarker(self, cam, a2, a3); return; }
    float *t = &FIELD(cam, CAM_TANX, float), keep = *t;
    *t = keep * k;
    o_SunMarker(self, cam, a2, a3);
    *t = keep;
}
static void hook_sun_marker(void) {
    if (!cfg.widescreen || !cfg.fix_sun_halo || o_SunMarker) return;
    HMODULE env = GetModuleHandleA("EnvSim.act");
    if (!env) { slog("widescreen: EnvSim.act not loaded, sun marker left alone"); return; }
    /* sub esp,0xc; push esi; push 0; push 0; mov esi,ecx ... and the epilogue `ret 0xc` at +0x136 (arg count) */
    hook_checked("widescreen: sun marker EnvSim.act+0x12200", (BYTE *)env + ENVSIM_SUN_MARKER,
                 "\x83\xec\x0c\x56\x6a\x00\x6a\x00\x8b\xf1", 10, 0x136, "\xc2\x0c\x00", 3, (void *)h_SunMarker, &o_SunMarker);
}

/* Sun glare strength: sh3.exe!0x00503ce0 multiplies the occlusion count by 1/3072 (sh3.exe!0x005308d8 =
   3 quads x 32x32 game pixels). The probe quads are drawn in game pixels mapped to the real backbuffer, so the count
   grows with (realH/gameH)^2 (21930 at 6880x2880) and the halo saturates. Scale the stored result back.
   Kernel sOcclusionQuery::Poll (0x171b0) and StopCounter (0x17160) both store the count at QUERY_COUNT
   (-1 = not ready); sh3.exe's glare code is their only user. */
static void sun_count_scale(void *q) {
    if (!q) return;
    unsigned *c = &FIELD(q, QUERY_COUNT, unsigned);
    if (*c == 0xffffffffu) return;
    /* Only copies from the backbuffer are scaled: the main view can also be rendered into a game-sized render
       target ("GameRenderTarget", sh3.exe!0x004d90f0), where the count is already at the game's scale. */
    if (!cfg.sun_count_scale || !g_probeRemapped || !ws_on() || g_realH <= g_bbH) return;
    double s = (double)g_bbH / (double)g_realH;
    *c = (unsigned)((double)*c * s * s + 0.5);
}
static unsigned (__thiscall *o_QueryPoll)(void *);
static unsigned __fastcall h_QueryPoll(void *q, void *edx) {
    (void)edx;
    unsigned r = o_QueryPoll(q);
    sun_count_scale(q);
    /* Poll returns 0 without storing anything when the query object is missing */
    return (r == 0xffffffffu || !FIELD(q, QUERY_OBJ, void *)) ? r : FIELD(q, QUERY_COUNT, unsigned);
}
static void (__thiscall *o_QueryStop)(void *);
static void __fastcall h_QueryStop(void *q, void *edx) { (void)edx; o_QueryStop(q); sun_count_scale(q); }

/* Sun glare probe: Kernel!FUN_1001bc20 (call at Kernel+0x1bd3c) StretchRects a small square around the sun from
   the backbuffer into a 32x32 render target, then alpha-tests it inside an occlusion query to set the halo
   strength. It computes x and the bottom-up y in the game's own pixels but flips/clips with the REAL backbuffer
   height, so with a bigger real backbuffer the patch lands far from the sun. Map it back to real pixels. */
static HRESULT (WINAPI *o_StretchRect)(IDirect3DDevice9 *, IDirect3DSurface9 *, const RECT *, IDirect3DSurface9 *, const RECT *, D3DTEXTUREFILTERTYPE);
static HRESULT WINAPI h_StretchRect(IDirect3DDevice9 *dev, IDirect3DSurface9 *s, const RECT *sr, IDirect3DSurface9 *ds, const RECT *dr,
                                    D3DTEXTUREFILTERTYPE f) {
    if (dev == g_dev && sr && s != g_bbSurf && (sr->right - sr->left) == 32 && (sr->bottom - sr->top) == 32) g_probeRemapped = 0;
    /* Kernel passes an explicit full dest rect (0,0,32,32); accept NULL or a rect starting at 0,0. */
    if (dev == g_dev && ws_on() && cfg.fix_sun_probe && s && s == g_bbSurf && sr && ds && (!dr || (dr->left == 0 && dr->top == 0))) {
        D3DSURFACE_DESC dd;
        LONG w = sr->right - sr->left, h = sr->bottom - sr->top;
        if (w > 0 && w == h && w <= 128 && SUCCEEDED(IDirect3DSurface9_GetDesc(ds, &dd)) && dd.Width <= 128 && dd.Height <= 128) {
            float sx = (float)g_realW / (float)g_bbW, sy = (float)g_realH / (float)g_bbH;   /* g_real includes supersampling */
            LONG RW = g_realW, RH = g_realH;
            if (!cfg.widescreen) sx = sy = (float)RH / (float)g_bbH;   /* scaled output: same aspect, uniform scale */
            float yb = (float)(RH - sr->bottom);              /* bottom edge, game pixels from the bottom */
            float xl = (float)sr->left;
            RECT r;
            r.left = (LONG)(xl * sx);
            r.right = (LONG)((xl + w) * sx);
            r.bottom = RH - (LONG)(yb * sy);
            r.top = RH - (LONG)((yb + h) * sy);
            if (r.left < 0) r.left = 0;
            if (r.top < 0) r.top = 0;
            if (r.right > RW) r.right = RW;
            if (r.bottom > RH) r.bottom = RH;
            static int logged;
            if (logged < 5) {
                logged++;
                slog("sun probe copy %ld,%ld,%ld,%ld -> %ld,%ld,%ld,%ld (real %ldx%ld)", sr->left, sr->top, sr->right, sr->bottom,
                     r.left, r.top, r.right, r.bottom, RW, RH);
            }
            if (r.right > r.left && r.bottom > r.top) { g_probeRemapped = 1; return o_StretchRect(dev, s, &r, ds, dr, D3DTEXF_LINEAR); }
        }
    }
    return o_StretchRect(dev, s, sr, ds, dr, f);
}

void install_sun_hooks(void) {
    if (cfg.fix_sun_probe && g_kernel)
        slog("sun glare count hooks %s / %s",
             MH_StatusToString(hook_export((HMODULE)g_kernel, "?Poll@sOcclusionQuery@@QAEIXZ", (void *)h_QueryPoll, &o_QueryPoll)),
             MH_StatusToString(hook_export((HMODULE)g_kernel, "?StopCounter@sOcclusionQuery@@QAEXXZ", (void *)h_QueryStop, &o_QueryStop)));
    int ws = cfg.widescreen && cfg.fix_sun_halo;
    if (cfg.widescreen && !cfg.fix_sun_halo) slog("widescreen: sun halo fix off");
    if (!ws && cfg.sun_halo_strength == 1.0f) return;
    /* sub esp,0x110; push ebx; mov ebx,ecx; mov eax,[ebx]; push esi */
    hook_checked(ws ? "sun halo sh3.exe!0x00503940 (widescreen position, strength)" : "sun halo sh3.exe!0x00503940 (strength)", (void *)SH3_SUN_HALO,
                 "\x81\xec\x10\x01\x00\x00\x53\x8b\xd9\x8b\x03\x56", 12, 0, NULL, 0, (void *)h_SunHalo, &o_SunHalo);
}

/* Device method hooks (called once from device.c's CreateDevice hook, before MH_EnableHook). */
void sun_hook_device(void **vt) {
    MH_CreateHook(vt[34], (void *)h_StretchRect, (void **)&o_StretchRect);
    hook_sun_marker();
}
