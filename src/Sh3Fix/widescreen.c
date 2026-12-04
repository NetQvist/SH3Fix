// widescreen.c - Hor+ for monitors wider than the game's size ([Widescreen] Enabled=1).
// The game keeps running at its own "virtual" size (GWX-KC, OAE: 1920x1080; its interface layout is in those pixels).
// Only the real D3D backbuffer is the monitor size (g_realW x g_realH):
//  - real SetViewport (device.c): a full virtual viewport becomes the full backbuffer; any other viewport (interface
//    sub-views, scope view) is scaled by s = realH/virtH and centred (ws_map_viewport);
//  - sCamera::SetParameters: full-width cameras get tanX*k, k = (realW/realH)/(virtW/virtH). The 3D scene widens
//    and interface geometry, built for the original tanX, lands in the centred 16:9 region at full height. The
//    stored tanX/pixel aspect are put back to the caller's values because the game reads them back and re-applies
//    them. Only applied while Kernel's W,H are the virtual backbuffer size, so render-target cameras are left alone;
//  - the GameRenderTarget scene pass (WidenSceneEffects) keeps the camera's factor;
//  - mouse: the centred virtual-aspect mapping (window.c) already matches.
#include "sh3fix.h"

int ws_on(void) { return g_realW > 0 && g_bbW > 0; }   /* real backbuffer differs from the game's size */

static int kernel_w(void) { return g_kernel ? FIELD(g_kernel, KERNEL_PP_GLOBAL, int) : 0; }
static int kernel_h(void) { return g_kernel ? FIELD(g_kernel, KERNEL_PP_GLOBAL + 4, int) : 0; }

float ws_k(void) {
    if (!ws_on() || !g_kernel) return 1.0f;
    int w = kernel_w(), h = kernel_h();
    if (w != g_bbW || h != g_bbH) return 1.0f;    /* render target or not set up yet */
    float k = ((float)g_realW / (float)g_realH) / ((float)w / (float)h);
    return k > 1.0001f ? k : 1.0f;
}

/* Cameras kept at 16:9 in a centred viewport */
static void *g_pillar[16];
static int g_npillar;
int is_pillar(void *cam) { for (int i = 0; i < g_npillar; i++) if (g_pillar[i] == cam) return 1; return 0; }

/* Cameras h_SetParameters widened, with their factor (removed when set up again without widening). */
static struct { void *cam; float k; } g_wide[16];
static int g_nwide;
void wide_cam_set(void *cam, float k) {
    int i;
    for (i = 0; i < g_nwide; i++) if (g_wide[i].cam == cam) break;
    if (k == 1.0f) { if (i < g_nwide) g_wide[i] = g_wide[--g_nwide]; return; }
    if (i == g_nwide) {
        if (g_nwide == 16) { static int warned; if (!warned++) slog("widescreen: widened camera table full"); return; }
        g_nwide++;
    }
    g_wide[i].cam = cam; g_wide[i].k = k;
}
float wide_cam_k(void *cam) { for (int i = 0; i < g_nwide; i++) if (g_wide[i].cam == cam) return g_wide[i].k; return 1.0f; }

void *g_curCam;
static void (__thiscall *o_SetActive)(void *);
static void __fastcall h_SetActive(void *self, void *edx) { (void)edx; g_curCam = self; o_SetActive(self); g_curCam = NULL; }

/* Scene render target: while a screen effect runs (GWX: the waterline effect in free camera), sh3.exe!0x004d90f0
   renders the main view into the 1024x1024 texture "GameRenderTarget" (Kernel sCamera::SetRenderTarget swaps
   Kernel's W,H to the texture size and calls SetParameters again), then SH3_SCENE_BLIT draws it back over the view
   with a 2D quad. ws_k() is 1 there (W,H aren't the game size), so the scene came out 16:9 in the centre. With
   WidenSceneEffects, a widened camera keeps its factor for that pass. */
void *g_rtCam;
float g_rtK = 1.0f;
int g_inSceneBlit;

typedef void (__thiscall *SetParams_t)(void *, float, float, float, float, float, float, float, float, float, float);
static SetParams_t o_SetParameters;
static void __fastcall h_SetParameters(void *self, void *edx, float x0, float y0, float x1, float y1, float zf, float zn,
                                       float tanX, float pa, float sx, float sy) {
    (void)edx;
    float k = self && self == g_rtCam ? g_rtK : ws_k();
    {   /* diagnostics: log distinct parameter sets (capped) */
        static float seen[64][8]; static int nseen;
        float cur[8] = {x0, y0, x1, y1, zn, tanX, pa, k};
        if (seen_first(seen, &nseen, 64, cur, sizeof cur))
            dlog("SetParameters cam=%p vp=%.4f,%.4f-%.4f,%.4f zf=%.1f zn=%.3f tanX=%.4f pa=%.3f shift=%.3f,%.3f kernelWH=%dx%d k=%.3f from %p",
                 self, x0, y0, x1, y1, zf, zn, tanX, pa, sx, sy, kernel_w(), kernel_h(), k, __builtin_return_address(0));
    }
    /* Pillarbox camera: tanX 0.5 / zf 20 / zn 0.05 (Kernel-created; loading screens, message boxes). The loading-screen
       refit assumes the unwidened projection, so it keeps 16:9 in a centred viewport. */
    int pillar = tanX > 0.4999f && tanX < 0.5001f && zf > 19.9f && zf < 20.1f && zn > 0.0499f && zn < 0.0501f;
    for (int i = 0; i < g_npillar; i++) if (g_pillar[i] == self) { if (!pillar) g_pillar[i] = g_pillar[--g_npillar]; pillar = -1; break; }
    if (pillar == 1 && g_npillar < 16) g_pillar[g_npillar++] = self;
    if (pillar || k == 1.0f || !(x0 <= 0.001f && x1 >= 0.999f)) {
        wide_cam_set(self, 1.0f);
        o_SetParameters(self, x0, y0, x1, y1, zf, zn, tanX, pa, sx, sy);
        return;
    }
    /* Kernel derives tanY = tanX·(vpH·H)/(vpW·W·pa) with its W,H = the game's 16:9 size. Widening only tanX
       widens tanY by k too, which stretches the whole 3D image horizontally by k on the wider real backbuffer
       (oval sun). CorrectAspect passes pa·k as well, so tanY keeps its 16:9 value (true Hor+). Both stored
       inputs are written back: callers re-read them and pass them in again. */
    float pk = cfg.correct_aspect ? pa * k : pa;
    o_SetParameters(self, x0, y0, x1, y1, zf, zn, tanX * k, pk, sx, sy);
    FIELD(self, CAM_TANX, float) = tanX;
    FIELD(self, CAM_PIXASPECT, float) = pa;
    wide_cam_set(self, k);
}

/* Kernel calls SetParameters internally and relies on ECX still holding the camera afterwards (whole-program
   optimisation): sCamera::SetRenderTarget does `call SetParameters; mov edx,[esi]; call [edx+0x44]` with no
   `mov ecx`. A C detour is free to change ECX, which crashed SetActive with a NULL camera once the texture pass
   took the widened path (GWX water effect, 2026-12-04). This stub calls the detour and returns with ECX = this. */
void *sh3fix_sp_detour __asm__("sh3fix_sp_detour");
__attribute__((naked)) static void h_SetParametersStub(void) {
    __asm__ volatile (
        ".intel_syntax noprefix\n"
        "push ecx\n"                                   /* this; the 10 stack args now start at esp+8 */
        ".rept 10\n push dword ptr [esp+44]\n .endr\n"  /* copy arg10..arg1 */
        "call dword ptr [sh3fix_sp_detour]\n"          /* __fastcall(self = ecx, edx, 10 args), pops 40 */
        "pop ecx\n"
        "ret 40\n"
        ".att_syntax\n");
}

/* Real viewport for a viewport given in virtual backbuffer pixels. */
void ws_map_viewport(const D3DVIEWPORT9 *v, D3DVIEWPORT9 *o) {
    *o = *v;
    if ((LONG)v->X == 0 && (LONG)v->Y == 0 && (LONG)v->Width == g_bbW && (LONG)v->Height == g_bbH && !(g_curCam && is_pillar(g_curCam))) {
        o->Width = (DWORD)g_realW; o->Height = (DWORD)g_realH;
        return;
    }
    float s = (float)g_realH / (float)g_bbH, off = ((float)g_realW - (float)g_bbW * s) * 0.5f;
    o->X = (DWORD)(off + v->X * s + 0.5f);
    o->Y = (DWORD)(v->Y * s + 0.5f);
    o->Width = (DWORD)(v->Width * s + 0.5f);
    o->Height = (DWORD)(v->Height * s + 0.5f);
}

/* ---------- scene render-target effects ---------- */
static void (__thiscall *o_CamSetRT)(void *, void *, int, int, float, float, float, float, float);
static void __fastcall h_CamSetRT(void *self, void *edx, void *tex, int a, int b, float x0, float y0, float x1, float y1, float pa) {
    (void)edx;
    float k = wide_cam_k(self);
    const char *name = tex ? FIELD(tex, TEX_NAME, const char *) : NULL;
    if (cfg.widen_scene_effects && k > 1.0f && name && readable(name, 17) && lstrcmpiA(name, "GameRenderTarget") == 0) {
        static int logged;
        if (logged++ < 3) slog("widescreen: scene render target %s %dx%d widened k=%.3f", name, FIELD(tex, TEX_W, int), FIELD(tex, TEX_H, int), k);
        g_rtCam = self; g_rtK = k;
    }
    o_CamSetRT(self, tex, a, b, x0, y0, x1, y1, pa);
}
static void (__thiscall *o_CamReleaseRT)(void *);
static void __fastcall h_CamReleaseRT(void *self, void *edx) {
    (void)edx;
    if (self == g_rtCam) g_rtCam = NULL;
    o_CamReleaseRT(self);
}
/* sh3.exe!SH3_SCENE_BLIT (fastcall(view), plain ret): draws GameRenderTarget back over the view with a 2D quad whose
   points are on its stack, x = 0 / the game width. interface.c's DrawPrimitive hook widens such quads while it runs. */
static void (__fastcall *o_SceneBlit)(void *);
static void __fastcall h_SceneBlit(void *view) { g_inSceneBlit++; o_SceneBlit(view); g_inSceneBlit--; }

static void hook_scene_effects(HMODULE k) {
    void *srt = (void *)GetProcAddress(k, "?SetRenderTarget@sCamera@@QAEXPAUsTexture@@HHMMMMM@Z");
    void *rrt = (void *)GetProcAddress(k, "?ReleaseRenderTarget@sCamera@@QAEXXZ");
    if (!srt || !rrt) { slog("widescreen: scene effect widening not installed (exports %p %p)", srt, rrt); return; }
    /* sub esp,0x108; push ebx; push esi; mov esi,ecx; fild [esi+0x198] ... first ret at +0x440 */
    if (!hook_checked("widescreen: scene blit sh3.exe!0x00504170", (void *)SH3_SCENE_BLIT,
                      "\x81\xec\x08\x01\x00\x00\x53\x56\x8b\xf1\xdb\x86\x98\x01\x00\x00", 16, 0x440, "\xc3", 1,
                      (void *)h_SceneBlit, &o_SceneBlit))
        return;
    slog("widescreen: scene effect hooks %s / %s",
         MH_StatusToString(MH_CreateHook(srt, (void *)h_CamSetRT, (void **)&o_CamSetRT)),
         MH_StatusToString(MH_CreateHook(rrt, (void *)h_CamReleaseRT, (void **)&o_CamReleaseRT)));
}

void install_widescreen_hooks(void) {
    HMODULE k = (HMODULE)g_kernel;
    sh3fix_sp_detour = (void *)h_SetParameters;
    slog("widescreen: sCamera::SetParameters hook %s",
         MH_StatusToString(hook_export(k, "?SetParameters@sCamera@@QAEXMMMMMMMMMM@Z", (void *)h_SetParametersStub, &o_SetParameters)));
    if (cfg.widen_scene_effects) hook_scene_effects(k);
    slog("widescreen: sCamera::SetActive hook %s",
         MH_StatusToString(hook_export(k, "?SetActive@sCamera@@UAEXXZ", (void *)h_SetActive, &o_SetActive)));
}
