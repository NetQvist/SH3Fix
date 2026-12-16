// Unit tests for Sh3Fix: the plugin sources are compiled straight into this program (unity build), so the tests can
// reach its static functions and globals. Each test sets the globals it needs, swaps the original-function pointers
// (o_*) for recorders and calls the detours (h_*) or helpers directly, with fake game objects (cameras, textures,
// query objects) and a fake D3D device.
// Built and run by src/tests/run_tests.ps1. The exe uses image base 0x01000000, so it never overlaps the fixed
// sh3.exe addresses (0x00400000..) the plugin knows about.
#include "sh3fix_all.h"   /* includes every Sh3Fix source file */

/* ---------- mini test framework ---------- */
static int g_fail, g_pass;
static const char *volatile g_test;   /* volatile: read by the crash handler */
#define CHECK(c) do { if (c) g_pass++; else { g_fail++; printf("FAIL [%s] %s:%d: %s\n", g_test, __FILE__, __LINE__, #c); } } while (0)
#define CHECK_I(a, b) do { long long _a = (long long)(a), _b = (long long)(b); if (_a == _b) g_pass++; else { g_fail++; \
    printf("FAIL [%s] %s:%d: %s == %lld, expected %lld\n", g_test, __FILE__, __LINE__, #a, _a, _b); } } while (0)
#define CHECK_F(a, b) do { double _a = (double)(a), _b = (double)(b), _d = _a - _b; if (_d < 0) _d = -_d; \
    if (_d <= 1e-4 * (1.0 + (_b < 0 ? -_b : _b))) g_pass++; else { g_fail++; \
    printf("FAIL [%s] %s:%d: %s == %.6f, expected %.6f\n", g_test, __FILE__, __LINE__, #a, _a, _b); } } while (0)
#define TEST(name) static void name(void)
/* Install a recorder as a hook's original-function pointer. The recorders are __fastcall stand-ins for __thiscall code;
   calling them through the o_* pointer is fine at the machine level, but if the compiler could see which function the
   pointer holds it would treat the convention mismatch as undefined behaviour and drop the call. The empty asm with a
   memory clobber hides the stored value. */
#define SET_ORIG(o, fn) do { *(void **)&(o) = (void *)(fn); __asm__ volatile("" ::: "memory"); } while (0)
static int g_verbose;
#define RUN(name) do { g_test = #name; if (g_verbose) printf("%s\n", #name); reset_state(); name(); } while (0)

/* ---------- shared fixtures ---------- */
static BYTE g_kernelBuf[0x68600];       /* fake Kernel.dll image: present-params global at +0x685c4 */
static UINT_PTR g_testLo, g_testHi;     /* this exe's image */
static HWND g_testWnd;                  /* hidden popup, client 2000x1000 at 0,0 */

static void kernel_wh(int w, int h) { *(int *)(g_kernelBuf + 0x685c4) = w; *(int *)(g_kernelBuf + 0x685c8) = h; }
static void *cam_new(void) { return calloc(1, 0x400); }
static float cam_f(void *cam, int off) { return *(float *)((BYTE *)cam + off); }
static void cam_setf(void *cam, int off, float v) { *(float *)((BYTE *)cam + off) = v; }

static void reset_state(void) {
    memset(&cfg, 0, sizeof cfg);
    cfg.enabled = 1; cfg.pillarbox = 1; cfg.correct_aspect = 1; cfg.supersample = 1;
    g_hwnd = NULL; g_active = 1;
    g_clipOn = 0; SetRectEmpty(&g_clipRect); g_clipFg = GetForegroundWindow; g_clipSet = ClipCursor;
    g_exeLo = g_testLo; g_exeHi = g_testHi;
    g_bbW = 1920; g_bbH = 1080; g_realW = 0; g_realH = 0;
    g_kernel = (UINT_PTR)g_kernelBuf; kernel_wh(1920, 1080);
    g_npillar = 0; g_nwide = 0; g_curCam = NULL; g_rtCam = NULL; g_rtK = 1.0f; g_inSceneBlit = 0;
    g_dev = NULL; g_uiDepth = 0; g_gameW = g_gameH = 0; g_game = NULL; g_menuPath[0] = 0;
    g_bbSurf = NULL; g_rtIsBB = 1; memset(&g_realVp, 0, sizeof g_realVp); g_sidesCleared = 0; g_ssActive = 1;
    g_slbIndexing = 0; g_idxBroken = 0; memset(&g_lbStats, 0, sizeof g_lbStats);
    g_exDevice = 0;
    g_ldCheck = -1; g_ldLast = 0; g_ldShown = g_ldSkipped = 0;    g_stride0 = 0; g_lsHave = 0; g_probeRemapped = 0; g_presents = 100;   /* skip the first-presents logging */
    SetRect(&g_mon, 0, 0, 3440, 1440);
}
/* widescreen 3440x1440 real backbuffer, 1920x1080 game: k = (3440/1440)/(1920/1080) */
#define WS_K ((3440.0f / 1440.0f) / (1920.0f / 1080.0f))
static void ws_setup(void) { cfg.widescreen = 1; g_realW = 3440; g_realH = 1440; }

/* ---------- recorders ---------- */
static struct { int calls; void *self; float a[10]; float storedTanX, storedPa; void *ecx; } rSP;
static void __fastcall rec_SetParameters(void *self, void *edx, float x0, float y0, float x1, float y1, float zf, float zn,
                                         float tanX, float pa, float sx, float sy) {
    (void)edx;
    rSP.calls++; rSP.self = self;
    float a[10] = {x0, y0, x1, y1, zf, zn, tanX, pa, sx, sy};
    memcpy(rSP.a, a, sizeof a);
    cam_setf(self, 0xe4, tanX); cam_setf(self, 0xec, pa);   /* Kernel stores its inputs */
}

TEST(t_ws_k) {
    CHECK_F(ws_k(), 1.0f);                       /* widescreen off */
    ws_setup();
    CHECK_F(ws_k(), WS_K);
    kernel_wh(1024, 1024);                       /* render target size in Kernel's W,H */
    CHECK_F(ws_k(), 1.0f);
    kernel_wh(1920, 1080); g_realW = 1920; g_realH = 1080;
    CHECK_F(ws_k(), 1.0f);                       /* same aspect */
}

TEST(t_set_parameters) {
    ws_setup();
    SET_ORIG(o_SetParameters, rec_SetParameters);
    void *cam = cam_new();
    /* full-width camera: widened, stored inputs restored */
    h_SetParameters(cam, NULL, 0, 0, 1, 1, 5000, 1, 0.7f, 1.0f, 0, 0);
    CHECK_I(rSP.calls, 1);
    CHECK_F(rSP.a[6], 0.7f * WS_K);
    CHECK_F(rSP.a[7], 1.0f * WS_K);
    CHECK_F(cam_f(cam, 0xe4), 0.7f);
    CHECK_F(cam_f(cam, 0xec), 1.0f);
    CHECK_F(wide_cam_k(cam), WS_K);
    /* CorrectAspect off: pixel aspect passed unchanged */
    cfg.correct_aspect = 0;
    h_SetParameters(cam, NULL, 0, 0, 1, 1, 5000, 1, 0.7f, 1.0f, 0, 0);
    CHECK_F(rSP.a[6], 0.7f * WS_K);
    CHECK_F(rSP.a[7], 1.0f);
    cfg.correct_aspect = 1;
    /* partial viewport: untouched, removed from the widened list */
    h_SetParameters(cam, NULL, 0, 0, 0.5f, 1, 5000, 1, 0.7f, 1.0f, 0, 0);
    CHECK_F(rSP.a[6], 0.7f);
    CHECK_F(wide_cam_k(cam), 1.0f);
    /* Kernel W,H not the game size (render target): untouched */
    kernel_wh(1024, 1024);
    h_SetParameters(cam, NULL, 0, 0, 1, 1, 5000, 1, 0.7f, 1.0f, 0, 0);
    CHECK_F(rSP.a[6], 0.7f);
    /* ...unless it is the widened GameRenderTarget camera */
    g_rtCam = cam; g_rtK = 1.25f;
    h_SetParameters(cam, NULL, 0, 0, 1, 1, 5000, 1, 0.7f, 1.0f, 0, 0);
    CHECK_F(rSP.a[6], 0.7f * 1.25f);
    CHECK_F(wide_cam_k(cam), 1.25f);
    g_rtCam = NULL; kernel_wh(1920, 1080);
    /* pillarbox camera (tanX 0.5, zf 20, zn 0.05): untouched and remembered */
    void *pc = cam_new();
    h_SetParameters(pc, NULL, 0, 0, 1, 1, 20.0f, 0.05f, 0.5f, 1.0f, 0, 0);
    CHECK_F(rSP.a[6], 0.5f);
    CHECK(is_pillar(pc));
    CHECK_F(wide_cam_k(pc), 1.0f);
    h_SetParameters(pc, NULL, 0, 0, 1, 1, 20.0f, 0.05f, 0.5f, 1.0f, 0, 0);   /* still one entry */
    CHECK_I(g_npillar, 1);
    /* same camera set up as a normal camera: leaves the pillar list (and stays unwidened for that call) */
    h_SetParameters(pc, NULL, 0, 0, 1, 1, 5000, 1, 0.7f, 1.0f, 0, 0);
    CHECK(!is_pillar(pc));
    CHECK_F(rSP.a[6], 0.7f);
    h_SetParameters(pc, NULL, 0, 0, 1, 1, 5000, 1, 0.7f, 1.0f, 0, 0);
    CHECK_F(rSP.a[6], 0.7f * WS_K);
    free(cam); free(pc);
}

/* Calls the naked SetParameters stub like Kernel does (thiscall, 10 stack args) and reports ECX and the stack
   pointer change after it returns. */
static void *call_sp_stub(void *cam, const float *a, int *espDelta) {
    void *ecxAfter; UINT_PTR e0, e1;
    __asm__ volatile (
        "movl %%esp, %[e0]\n"
        "pushl 36(%[a])\n pushl 32(%[a])\n pushl 28(%[a])\n pushl 24(%[a])\n pushl 20(%[a])\n"
        "pushl 16(%[a])\n pushl 12(%[a])\n pushl 8(%[a])\n pushl 4(%[a])\n pushl 0(%[a])\n"
        "movl %[cam], %%ecx\n"
        "call *%[fn]\n"
        "movl %%ecx, %[out]\n"
        "movl %%esp, %[e1]\n"
        : [out] "=m"(ecxAfter), [e0] "=m"(e0), [e1] "=m"(e1)
        : [cam] "S"(cam), [a] "D"(a), [fn] "b"(h_SetParametersStub)
        : "eax", "ecx", "edx", "memory", "cc");
    *espDelta = (int)(e1 - e0);
    return ecxAfter;
}
TEST(t_set_parameters_stub) {
    ws_setup();
    SET_ORIG(o_SetParameters, rec_SetParameters);
    sh3fix_sp_detour = (void *)h_SetParameters;
    void *cam = cam_new();
    float a[10] = {0, 0, 1, 1, 5000, 1, 0.7f, 1.0f, 0.25f, -0.5f};
    int d = -1;
    rSP.calls = 0;
    void *ecx = call_sp_stub(cam, a, &d);
    CHECK(ecx == cam);
    CHECK_I(d, 0);
    CHECK_I(rSP.calls, 1);
    CHECK(rSP.self == cam);
    CHECK_F(rSP.a[0], 0); CHECK_F(rSP.a[2], 1); CHECK_F(rSP.a[4], 5000); CHECK_F(rSP.a[5], 1);
    CHECK_F(rSP.a[6], 0.7f * WS_K); CHECK_F(rSP.a[8], 0.25f); CHECK_F(rSP.a[9], -0.5f);
    free(cam);
}

static struct { int calls; float tanX, pa, strength; void *a2, *a3; } rSun;

static void __fastcall rec_SunHalo(void *self, void *edx, void *cam) {
    (void)edx; rSun.calls++; rSun.tanX = cam_f(cam, 0xe4); rSun.pa = cam_f(cam, 0xec); rSun.strength = cam_f(self, GLARE_STRENGTH);
}
static void __fastcall rec_SunMarker(void *self, void *edx, void *cam, void *a2, void *a3) {
    (void)self; (void)edx; rSun.calls++; rSun.tanX = cam_f(cam, 0xe4); rSun.pa = cam_f(cam, 0xec); rSun.a2 = a2; rSun.a3 = a3;
}
TEST(t_sun_halo_marker) {
    ws_setup(); cfg.fix_sun_halo = 1;
    SET_ORIG(o_SunHalo, rec_SunHalo);
    SET_ORIG(o_SunMarker, rec_SunMarker);
    void *glare = cam_new(), *cam = cam_new();

    cam_setf(cam, 0xe4, 0.7f); cam_setf(cam, 0xec, 1.0f);
    wide_cam_set(cam, WS_K);
    h_SunHalo(glare, NULL, cam);
    CHECK_F(rSun.tanX, 0.7f * WS_K);
    CHECK_F(rSun.pa, 1.0f * WS_K);
    CHECK_F(cam_f(cam, 0xe4), 0.7f); CHECK_F(cam_f(cam, 0xec), 1.0f);
    cfg.correct_aspect = 0;
    h_SunHalo(glare, NULL, cam);
    CHECK_F(rSun.pa, 1.0f);
    h_SunMarker(glare, NULL, cam, (void *)0x1234, (void *)0x5678);
    CHECK_F(rSun.tanX, 0.7f * WS_K);
    CHECK_F(rSun.pa, 1.0f);
    CHECK(rSun.a2 == (void *)0x1234 && rSun.a3 == (void *)0x5678);
    CHECK_F(cam_f(cam, 0xe4), 0.7f);
    /* unwidened camera: unchanged */
    wide_cam_set(cam, 1.0f);
    h_SunHalo(glare, NULL, cam);
    CHECK_F(rSun.tanX, 0.7f);
    cfg.fix_sun_halo = 0; wide_cam_set(cam, WS_K);
    h_SunHalo(glare, NULL, cam);
    CHECK_F(rSun.tanX, 0.7f);
    free(glare); free(cam);
}
TEST(t_sun_halo_strength) {
    ws_setup(); cfg.fix_sun_halo = 1; cfg.correct_aspect = 1;
    SET_ORIG(o_SunHalo, rec_SunHalo);
    void *glare = cam_new(), *cam = cam_new();
    cam_setf(cam, 0xe4, 0.7f); cam_setf(cam, 0xec, 1.0f);
    cam_setf(glare, GLARE_STRENGTH, 0.4f);
    /* 1 = the game's strength */
    cfg.sun_halo_strength = 1.0f; wide_cam_set(cam, 1.0f);
    h_SunHalo(glare, NULL, cam);
    CHECK_F(rSun.strength, 0.4f);
    /* scaled for the call only: the stored value is eased by the game each frame */
    cfg.sun_halo_strength = 2.5f;
    h_SunHalo(glare, NULL, cam);
    CHECK_F(rSun.strength, 1.0f); CHECK_F(rSun.tanX, 0.7f);
    CHECK_F(cam_f(glare, GLARE_STRENGTH), 0.4f);
    /* together with the widescreen position fix */
    wide_cam_set(cam, WS_K);
    h_SunHalo(glare, NULL, cam);
    CHECK_F(rSun.strength, 1.0f); CHECK_F(rSun.tanX, 0.7f * WS_K); CHECK_F(rSun.pa, 1.0f * WS_K);
    CHECK_F(cam_f(glare, GLARE_STRENGTH), 0.4f); CHECK_F(cam_f(cam, 0xe4), 0.7f); CHECK_F(cam_f(cam, 0xec), 1.0f);
    /* widescreen off: no camera change, strength still applied */
    cfg.widescreen = 0;
    h_SunHalo(glare, NULL, cam);
    CHECK_F(rSun.strength, 1.0f); CHECK_F(rSun.tanX, 0.7f);
    cfg.sun_halo_strength = 1.0f; cfg.widescreen = 1;
    free(glare); free(cam);
}

/* fake texture/material for DrawBitmap: cam+0x1d0 -> material, material+0x50 -> texture */
typedef struct { BYTE b[0x60]; } FakeMat;
static BYTE *tex_new(int w, int h, const char *name, int sTexture) {
    BYTE *t = calloc(1, 0x40);
    if (sTexture) *(UINT_PTR *)t = (UINT_PTR)g_kernelBuf + 0x568c8;
    *(const char **)(t + 0x1c) = name; *(int *)(t + 0x28) = w; *(int *)(t + 0x2c) = h;
    return t;
}
static void cam_set_texture(void *cam, FakeMat *m, BYTE *tex) { *(FakeMat **)((BYTE *)cam + 0x1d0) = m; *(BYTE **)(m->b + 0x50) = tex; }
static struct { int calls; F13 a; } rDB;
static void __fastcall rec_DrawBitmap(void *self, void *edx, F13 a) { (void)self; (void)edx; rDB.calls++; rDB.a = a; }
static int g_barDrawCalls;
static void __fastcall rec_CrewBarDraw(void *self, void *edx, void *camera) {
    (void)self; (void)edx; (void)camera; g_barDrawCalls++;
}
TEST(t_parked_crew_bars) {
    BYTE bar[0x100] = {0};
    void *cam = cam_new();
    ws_setup(); cfg.hide_damage_sprites = 1; wide_cam_set(cam, WS_K);
    SET_ORIG(o_CrewBarDraw, rec_CrewBarDraw); g_barDrawCalls = 0;
    FIELD(bar, 0x0c, unsigned) = 0x670000cfu;
    FIELD(bar, 0x78, float) = -100.0f; FIELD(bar, 0x7c, float) = 668.0f;
    h_CrewBarDraw(bar, NULL, cam); CHECK_I(g_barDrawCalls, 0);
    FIELD(bar, 0x0c, unsigned) = 0x670000d0u;
    h_CrewBarDraw(bar, NULL, cam); CHECK_I(g_barDrawCalls, 0);
    FIELD(bar, 0x84, float) = 5.0f;
    h_CrewBarDraw(bar, NULL, cam); CHECK_I(g_barDrawCalls, 1);
    FIELD(bar, 0x84, float) = 0.0f; FIELD(bar, 0x78, float) = 100.0f;
    h_CrewBarDraw(bar, NULL, cam); CHECK_I(g_barDrawCalls, 2);
    FIELD(bar, 0x78, float) = -100.0f; FIELD(bar, 0x0c, unsigned) = 0x670000ceu;
    h_CrewBarDraw(bar, NULL, cam); CHECK_I(g_barDrawCalls, 3);
    FIELD(bar, 0x0c, unsigned) = 0x670000cfu; cfg.hide_damage_sprites = 0;
    h_CrewBarDraw(bar, NULL, cam); CHECK_I(g_barDrawCalls, 4);
    cfg.hide_damage_sprites = 1; wide_cam_set(cam, 1.0f);
    h_CrewBarDraw(bar, NULL, cam); CHECK_I(g_barDrawCalls, 5);
    free(cam);
}
static F13 f13(float x, float y, float w, float h) { F13 a = {{x, y, w, h, -1, 1, 1, 1, 1, 0, 0, 1, 1}}; return a; }

TEST(t_draw_bitmap) {
    ws_setup(); cfg.widen_overlays = 1; cfg.hide_damage_sprites = 1;
    SET_ORIG(o_DrawBitmap, rec_DrawBitmap);
    void *cam = cam_new(); FakeMat m = {{0}};
    BYTE *small = tex_new(4, 4, "data/Menu/Layout/Bkgr.tga", 1), *big = tex_new(1920, 1080, "bg.tga", 1);
    float extra = 1920.0f * (WS_K - 1.0f) * 0.5f;
    wide_cam_set(cam, WS_K);
    cam_set_texture(cam, &m, small);
    h_DrawBitmap(cam, NULL, f13(0, 1080, 1920, 1080));
    CHECK_I(rDB.calls, 1);
    CHECK_F(rDB.a.f[0], -extra); CHECK_F(rDB.a.f[2], 1920 + 2 * extra);
    CHECK_F(rDB.a.f[1], 1080); CHECK_F(rDB.a.f[3], 1080); CHECK_F(rDB.a.f[12], 1);
    cam_set_texture(cam, &m, big);                   /* 1920-wide picture: kept */
    h_DrawBitmap(cam, NULL, f13(0, 1080, 1920, 1080));
    CHECK_F(rDB.a.f[0], 0); CHECK_F(rDB.a.f[2], 1920);
    cam_set_texture(cam, &m, small);                 /* not full width: kept */
    h_DrawBitmap(cam, NULL, f13(10, 100, 500, 50));
    CHECK_F(rDB.a.f[0], 10); CHECK_F(rDB.a.f[2], 500);
    *(FakeMat **)((BYTE *)cam + 0x1d0) = NULL;   /* untextured, no material: kept (widen needs a material) */
    h_DrawBitmap(cam, NULL, f13(0, 1080, 1920, 1080));
    CHECK_F(rDB.a.f[0], 0);
    cfg.widen_overlays = 0; cam_set_texture(cam, &m, small);
    h_DrawBitmap(cam, NULL, f13(0, 1080, 1920, 1080));
    CHECK_F(rDB.a.f[0], 0);
    /* damage sprites */
    BYTE *dmg = tex_new(1024, 1024, "data\\Menu\\Data\\Damage\\comp-7.tga", 1);
    BYTE *dmgFake = tex_new(1024, 1024, "data/menu/data/damage/comp-7.tga", 0);   /* not an sTexture */
    cam_set_texture(cam, &m, dmg);
    rDB.calls = 0;
    h_DrawBitmap(cam, NULL, f13(-1, -1, 0, 0));           /* parked: hidden */
    h_DrawBitmap(cam, NULL, f13(-600, 500, 400, 400));    /* fully left of the frame: hidden */
    h_DrawBitmap(cam, NULL, f13(1920, 500, 400, 400));    /* fully right: hidden */
    CHECK_I(rDB.calls, 0);
    h_DrawBitmap(cam, NULL, f13(-100, 500, 400, 400));    /* partly visible: drawn */
    CHECK_I(rDB.calls, 1);
    cam_set_texture(cam, &m, dmgFake);
    h_DrawBitmap(cam, NULL, f13(-1, -1, 0, 0));
    CHECK_I(rDB.calls, 2);
    cam_set_texture(cam, &m, dmg); wide_cam_set(cam, 1.0f);   /* unwidened camera: drawn */
    h_DrawBitmap(cam, NULL, f13(-1, -1, 0, 0));
    CHECK_I(rDB.calls, 3);
    cfg.hide_damage_sprites = 0; wide_cam_set(cam, WS_K);
    h_DrawBitmap(cam, NULL, f13(-1, -1, 0, 0));
    CHECK_I(rDB.calls, 4);
    free(cam); free(small); free(big); free(dmg); free(dmgFake);
}

/* DrawPrimitive quads: point tables in this exe's image (like sh3.exe's static table) */
static float P[4][15];
static float *PP[4] = {P[0], P[1], P[2], P[3]};
static struct { int calls; float x[4]; } rDP;
static void __fastcall rec_DrawPrimitive2D(void *self, void *edx, void *pts, int b) {
    (void)self; (void)edx; (void)b; rDP.calls++;
    for (int i = 0; i < 4; i++) rDP.x[i] = ((float **)pts)[i][0];
}
static void quad_x(float **pp, float a, float b, float c, float d) { pp[0][0] = a; pp[1][0] = b; pp[2][0] = c; pp[3][0] = d; }
TEST(t_draw_primitive) {
    ws_setup(); cfg.widen_overlays = 1;
    SET_ORIG(o_DrawPrimitive2D, rec_DrawPrimitive2D);
    void *cam = cam_new();
    wide_cam_set(cam, WS_K);
    float extra = 1920.0f * (WS_K - 1.0f) * 0.5f;
    quad_x(PP, 0, 1920, 1920, 0);
    h_DrawPrimitive2D(cam, NULL, PP, 1);
    CHECK_I(rDP.calls, 1);
    CHECK_F(rDP.x[0], -extra); CHECK_F(rDP.x[1], 1920 + extra); CHECK_F(rDP.x[2], 1920 + extra); CHECK_F(rDP.x[3], -extra);
    CHECK_F(P[0][0], 0); CHECK_F(P[1][0], 1920);   /* restored */
    h_DrawPrimitive2D(cam, NULL, PP, 0);          /* not screen space */
    CHECK_F(rDP.x[0], 0);
    quad_x(PP, 5, 1920, 1920, 5);                 /* not full width */
    h_DrawPrimitive2D(cam, NULL, PP, 1);
    CHECK_F(rDP.x[0], 5);
    /* points on the stack (outside the exe image): only widened inside the scene blit */
    float s[4][15] = {{0}}; float *sp[4] = {s[0], s[1], s[2], s[3]};
    quad_x(sp, 0, 1920, 1920, 0);
    h_DrawPrimitive2D(cam, NULL, sp, 1);
    CHECK_F(rDP.x[0], 0);
    g_inSceneBlit = 1; cfg.widen_scene_effects = 1; cfg.widen_overlays = 0;
    h_DrawPrimitive2D(cam, NULL, sp, 1);
    CHECK_F(rDP.x[0], -extra); CHECK_F(s[0][0], 0);
    g_inSceneBlit = 0; cfg.widen_overlays = 1;
    /* GameRenderTarget pass: full width = the camera's viewport width (1024) */
    g_rtCam = cam; *(int *)((BYTE *)cam + 0xc4) = 0; *(int *)((BYTE *)cam + 0xcc) = 1024;
    quad_x(PP, 0, 1024, 1024, 0);
    h_DrawPrimitive2D(cam, NULL, PP, 1);
    CHECK_F(rDP.x[0], -1024.0f * (WS_K - 1.0f) * 0.5f); CHECK_F(rDP.x[1], 1024 + 1024.0f * (WS_K - 1.0f) * 0.5f);
    CHECK_F(P[1][0], 1024);
    free(cam);
}

/* ---------- fake D3D device and surfaces ---------- */
static IDirect3DDevice9Vtbl fakeDevVt;
static IDirect3DDevice9 fakeDev = {&fakeDevVt};
typedef struct { IDirect3DSurface9Vtbl *lpVtbl; UINT w, h; } FakeSurf;
static IDirect3DSurface9Vtbl fakeSurfVt;
static HRESULT WINAPI fs_GetDesc(IDirect3DSurface9 *s, D3DSURFACE_DESC *d) {
    memset(d, 0, sizeof *d); d->Width = ((FakeSurf *)s)->w; d->Height = ((FakeSurf *)s)->h; d->Format = D3DFMT_X8R8G8B8; return S_OK;
}
static ULONG WINAPI fs_Release(IDirect3DSurface9 *s) { (void)s; return 1; }
static FakeSurf fsBB = {&fakeSurfVt, 3440, 1440}, fsProbe = {&fakeSurfVt, 32, 32}, fsOther = {&fakeSurfVt, 512, 512};
static struct { int scissorSet, scissorOn, scissorOff; RECT scissor; } rDev;
static HRESULT WINAPI fd_SetScissorRect(IDirect3DDevice9 *d, const RECT *r) { (void)d; rDev.scissorSet++; rDev.scissor = *r; return S_OK; }
static HRESULT WINAPI fd_SetRenderState(IDirect3DDevice9 *d, D3DRENDERSTATETYPE s, DWORD v) {
    (void)d; if (s == D3DRS_SCISSORTESTENABLE) { if (v) rDev.scissorOn++; else rDev.scissorOff++; } return S_OK;
}
static HRESULT WINAPI fd_GetBackBuffer(IDirect3DDevice9 *d, UINT a, UINT b, D3DBACKBUFFER_TYPE t, IDirect3DSurface9 **s) {
    (void)d; (void)a; (void)b; (void)t; *s = (IDirect3DSurface9 *)&fsBB; return S_OK;
}
static void fake_d3d_init(void) {
    fakeSurfVt.GetDesc = fs_GetDesc; fakeSurfVt.Release = fs_Release;
    fakeDevVt.SetScissorRect = fd_SetScissorRect; fakeDevVt.SetRenderState = fd_SetRenderState; fakeDevVt.GetBackBuffer = fd_GetBackBuffer;
}

TEST(t_ui_clip) {
    ws_setup(); g_dev = &fakeDev; memset(&rDev, 0, sizeof rDev);
    SET_ORIG(o_DrawBitmap, rec_DrawBitmap);
    void *cam = cam_new();
    h_DrawBitmap(cam, NULL, f13(10, 10, 10, 10));
    CHECK_I(rDev.scissorSet, 0);                 /* ClipInterface off */
    cfg.clip_interface = 1;
    ui_enter(); ui_enter();                      /* nested: set once */
    CHECK_I(rDev.scissorSet, 1);
    CHECK_I(rDev.scissor.left, 440); CHECK_I(rDev.scissor.right, 3000); CHECK_I(rDev.scissor.top, 0); CHECK_I(rDev.scissor.bottom, 1440);
    ui_leave();
    CHECK_I(rDev.scissorOff, 0);
    ui_leave();
    CHECK_I(rDev.scissorOff, 1);
    CHECK_I(g_uiDepth, 0);
    h_DrawBitmap(cam, NULL, f13(10, 10, 10, 10));
    CHECK_I(rDev.scissorOn, 2); CHECK_I(rDev.scissorOff, 2);
    free(cam);
}

TEST(t_map_viewport) {
    ws_setup();
    D3DVIEWPORT9 v = {0, 0, 1920, 1080, 0, 1}, o;
    ws_map_viewport(&v, &o);
    CHECK_I(o.X, 0); CHECK_I(o.Y, 0); CHECK_I(o.Width, 3440); CHECK_I(o.Height, 1440); CHECK_F(o.MaxZ, 1);
    D3DVIEWPORT9 sub = {100, 50, 200, 100, 0, 1};
    ws_map_viewport(&sub, &o);
    CHECK_I(o.X, 573); CHECK_I(o.Y, 67); CHECK_I(o.Width, 267); CHECK_I(o.Height, 133);
    void *pc = cam_new();
    g_pillar[g_npillar++] = pc; g_curCam = pc;   /* pillarbox camera keeps 16:9, centred */
    ws_map_viewport(&v, &o);
    CHECK_I(o.X, 440); CHECK_I(o.Y, 0); CHECK_I(o.Width, 2560); CHECK_I(o.Height, 1440);
    free(pc);
}

static struct { int calls; D3DVIEWPORT9 v; } rVP;
static HRESULT WINAPI rec_SetViewport(IDirect3DDevice9 *d, const D3DVIEWPORT9 *v) { (void)d; rVP.calls++; rVP.v = *v; return S_OK; }
static struct { int calls; DWORD n; D3DRECT r[2]; DWORD flags; D3DCOLOR c; } rCL;
static HRESULT WINAPI rec_Clear(IDirect3DDevice9 *d, DWORD n, const D3DRECT *r, DWORD f, D3DCOLOR c, float z, DWORD s) {
    (void)d; (void)z; (void)s; rCL.calls++; rCL.n = n; if (r && n <= 2) memcpy(rCL.r, r, n * sizeof *r); rCL.flags = f; rCL.c = c; return S_OK;
}
TEST(t_set_viewport_clear) {
    ws_setup(); g_dev = &fakeDev;
    SET_ORIG(o_SetViewport, rec_SetViewport); SET_ORIG(o_Clear, rec_Clear);
    D3DVIEWPORT9 v = {0, 0, 1920, 1080, 0, 1};
    h_SetViewport(&fakeDev, &v);
    CHECK_I(rVP.v.Width, 3440); CHECK_I(g_realVp.Width, 3440);
    h_Clear(&fakeDev, 0, NULL, D3DCLEAR_TARGET, 0, 1, 0);
    CHECK_I(g_sidesCleared, 1);
    g_sidesCleared = 0;
    h_Clear(&fakeDev, 0, NULL, D3DCLEAR_ZBUFFER, 0, 1, 0);   /* depth only */
    CHECK_I(g_sidesCleared, 0);
    D3DVIEWPORT9 sub = {100, 50, 200, 100, 0, 1};
    h_SetViewport(&fakeDev, &sub);
    h_Clear(&fakeDev, 0, NULL, D3DCLEAR_TARGET, 0, 1, 0);     /* partial viewport */
    CHECK_I(g_sidesCleared, 0);
    g_rtIsBB = 0;                                             /* render target: not mapped */
    h_SetViewport(&fakeDev, &v);
    CHECK_I(rVP.v.Width, 1920);
    g_rtIsBB = 1;
    IDirect3DDevice9 other = {&fakeDevVt};                     /* other device: not mapped */
    h_SetViewport(&other, &v);
    CHECK_I(rVP.v.Width, 1920);
    g_realW = 0;                                               /* widescreen off: passed through */
    h_SetViewport(&fakeDev, &sub);
    CHECK_I(rVP.v.X, 100);
}

/* The d3d9 runtime's own SetViewport/SetRenderTarget calls (e.g. inside a FLIPEX swap chain's Present) pass through
   untouched: here the test exe's image stands in for the runtime. */
static int rSRT;
static HRESULT WINAPI rec_SetRenderTarget(IDirect3DDevice9 *d, DWORD i, IDirect3DSurface9 *s) { (void)d; (void)i; (void)s; rSRT++; return S_OK; }
TEST(t_runtime_calls_pass_through) {
    ws_setup(); g_dev = &fakeDev;
    SET_ORIG(o_SetViewport, rec_SetViewport); SET_ORIG(o_SetRenderTarget, rec_SetRenderTarget);
    UINT_PTR lo = g_d3dLo, hi = g_d3dHi;   /* an earlier test's real device may have set the real range */
    g_d3dLo = g_d3dHi = 0;
    D3DVIEWPORT9 v = {0, 0, 1920, 1080, 0, 1};
    CHECK_I(d3d_runtime_call((void *)t_runtime_calls_pass_through), 0);   /* no range yet: nothing is the runtime */
    g_inRuntimePresent = 1;                                               /* inside the flip chain's Present: any caller */
    CHECK_I(d3d_runtime_call((void *)t_runtime_calls_pass_through), 1);   /* (sh3diag chained on top hides the runtime) */
    g_inRuntimePresent = 0;
    h_SetViewport(&fakeDev, &v);
    CHECK_I(rVP.v.Width, 3440);                                           /* the game's call: mapped */
    d3d_runtime_range((void *)t_runtime_calls_pass_through);
    CHECK_I(d3d_runtime_call((void *)t_runtime_calls_pass_through), 1);
    CHECK_I(d3d_runtime_call((void *)GetProcAddress(GetModuleHandleA("kernel32.dll"), "Sleep")), 0);
    D3DVIEWPORT9 real = {0, 0, 3440, 1440, 0, 1};
    h_SetViewport(&fakeDev, &real);
    CHECK_I(rVP.v.Width, 3440); CHECK_I(rVP.v.X, 0);                      /* the runtime's restore: not mapped again */
    IDirect3DSurface9 *other = (IDirect3DSurface9 *)&rSRT;
    g_rtIsBB = 1; rSRT = 0;
    h_SetRenderTarget(&fakeDev, 0, other);
    CHECK_I(rSRT, 1); CHECK_I(g_rtIsBB, 1);                               /* render target tracking unchanged */
    g_d3dLo = g_d3dHi = 0;
    h_SetRenderTarget(&fakeDev, 0, other);
    CHECK_I(g_rtIsBB, 0);
    g_rtIsBB = 1; g_d3dLo = lo; g_d3dHi = hi;
}

static D3DSAMPLERSTATETYPE rSamplerFail;
static DWORD rSamplerValue[3];
static int rSamplerCalls;
static HRESULT WINAPI rec_SetSamplerState(IDirect3DDevice9 *dev, DWORD sampler, D3DSAMPLERSTATETYPE state, DWORD value) {
    if (rSamplerCalls < 3) rSamplerValue[rSamplerCalls] = value;
    rSamplerCalls++;
    return state == rSamplerFail && value != D3DTEXF_LINEAR ? E_FAIL : S_OK;
}

TEST(t_anisotropic_sampler) {
    IDirect3DDevice9 other = {&fakeDevVt};
    IDirect3DDevice9 *oldDev = g_dev;
    g_dev = &fakeDev;
    SET_ORIG(o_SetSamplerState, rec_SetSamplerState);
    g_anisotropy = 16;
    CHECK_I(h_SetSamplerState(&fakeDev, 3, D3DSAMP_MINFILTER, D3DTEXF_LINEAR), S_OK);
    CHECK_I(rSamplerCalls, 2);
    CHECK_I(rSamplerValue[0], 16); CHECK_I(rSamplerValue[1], D3DTEXF_ANISOTROPIC);

    rSamplerCalls = 0;
    rSamplerFail = D3DSAMP_MINFILTER;
    CHECK_I(h_SetSamplerState(&fakeDev, 3, D3DSAMP_MINFILTER, D3DTEXF_LINEAR), S_OK);
    CHECK_I(rSamplerCalls, 3); CHECK_I(rSamplerValue[2], D3DTEXF_LINEAR);

    rSamplerCalls = 0;
    rSamplerFail = D3DSAMP_MAXANISOTROPY;
    CHECK_I(h_SetSamplerState(&fakeDev, 3, D3DSAMP_MINFILTER, D3DTEXF_LINEAR), S_OK);
    CHECK_I(rSamplerCalls, 2); CHECK_I(rSamplerValue[1], D3DTEXF_LINEAR);
    rSamplerFail = 0;

    rSamplerCalls = 0;
    h_SetSamplerState(&other, 3, D3DSAMP_MINFILTER, D3DTEXF_LINEAR);
    h_SetSamplerState(&fakeDev, D3DVERTEXTEXTURESAMPLER0, D3DSAMP_MINFILTER, D3DTEXF_LINEAR);
    g_inRuntimePresent++;
    h_SetSamplerState(&fakeDev, 3, D3DSAMP_MINFILTER, D3DTEXF_LINEAR);
    g_inRuntimePresent--;
    CHECK_I(rSamplerCalls, 3);
    for (int i = 0; i < 3; i++) CHECK_I(rSamplerValue[i], D3DTEXF_LINEAR);
    g_anisotropy = 0;
    g_dev = oldDev;
    SET_ORIG(o_SetSamplerState, NULL);
}

static struct { int calls; RECT src, dst; int hasSrc, hasDst; } rPR;
static HRESULT WINAPI rec_Present(IDirect3DDevice9 *d, const RECT *s, const RECT *t, HWND w, const RGNDATA *g) {
    (void)d; (void)w; (void)g; rPR.calls++;
    rPR.hasSrc = s != NULL; rPR.hasDst = t != NULL;
    if (s) rPR.src = *s; if (t) rPR.dst = *t;
    return S_OK;
}
TEST(t_present) {
    g_dev = &fakeDev; g_hwnd = g_testWnd;
    SET_ORIG(o_Present, rec_Present); SET_ORIG(o_Clear, rec_Clear); SET_ORIG(o_SetViewport, rec_SetViewport);
    /* plain (no output scaling): full-size present goes to the pillarboxed dest rect */
    h_Present(&fakeDev, NULL, NULL, NULL, NULL);
    CHECK(rPR.hasDst);
    CHECK_I(rPR.dst.left, 111); CHECK_I(rPR.dst.top, 0); CHECK_I(rPR.dst.right, 1888); CHECK_I(rPR.dst.bottom, 1000);
    RECT full = {0, 0, 1920, 1080}, part = {0, 0, 100, 100};
    h_Present(&fakeDev, &full, &full, NULL, NULL);
    CHECK_I(rPR.dst.left, 111);
    h_Present(&fakeDev, NULL, &part, NULL, NULL);
    CHECK_I(rPR.dst.right, 100);
    cfg.pillarbox = 0;
    h_Present(&fakeDev, NULL, NULL, NULL, NULL);
    CHECK(!rPR.hasDst);
    cfg.pillarbox = 1;
    IDirect3DDevice9 other = {&fakeDevVt};
    h_Present(&other, NULL, NULL, NULL, NULL);
    CHECK(!rPR.hasDst);
    /* scaled output (real backbuffer bigger, same aspect): dest rect too */
    g_realW = 2560; g_realH = 1440;
    h_Present(&fakeDev, NULL, NULL, NULL, NULL);
    CHECK(rPR.hasDst && !rPR.hasSrc); CHECK_I(rPR.dst.left, 111);
    /* widescreen: whole backbuffer, sides blacked out after frames that didn't clear them */
    ws_setup(); rCL.calls = 0; rVP.calls = 0;
    g_realVp.X = 0; g_realVp.Width = 3440; g_realVp.Height = 1440; g_realVp.MaxZ = 1;
    h_Present(&fakeDev, NULL, NULL, NULL, NULL);
    CHECK(!rPR.hasDst);
    CHECK_I(rCL.calls, 1); CHECK_I(rCL.n, 2);
    CHECK_I(rCL.r[0].x1, 0); CHECK_I(rCL.r[0].x2, 440); CHECK_I(rCL.r[1].x1, 3000); CHECK_I(rCL.r[1].x2, 3440); CHECK_I(rCL.r[1].y2, 1440);
    CHECK_I(rCL.c, 0xff000000);
    CHECK_I(rVP.calls, 2);                       /* full viewport, then the saved one again */
    g_sidesCleared = 1;
    h_Present(&fakeDev, NULL, NULL, NULL, NULL);
    CHECK_I(rCL.calls, 1);
    CHECK_I(g_sidesCleared, 0);
}

TEST(t_patch_checked) {
    static BYTE code[8] = {0x90, 0xb9, 0x00, 0x03, 0x00, 0x00, 0x90, 0x90};
    static const BYTE expect[5] = {0xb9, 0x00, 0x03, 0x00, 0x00}, repl[5] = {0xb9, 0x38, 0x04, 0x00, 0x00};
    CHECK_I(patch_checked("test", code + 1, expect, repl, 5), 1);
    CHECK(!memcmp(code + 1, repl, 5)); CHECK_I(code[0], 0x90); CHECK_I(code[6], 0x90);
    CHECK_I(patch_checked("test again", code + 1, expect, repl, 5), 0);   /* bytes no longer match: left alone */
    CHECK(!memcmp(code + 1, repl, 5));
    CHECK_I(patch_checked("unreadable", NULL, expect, repl, 5), 0);
}

TEST(t_skip_intro) {
    static BYTE code[] = {0x52, 0xff, 0x15, 0x7c, 0xd1, 0x51, 0x00, 0xa1};
    const BYTE original[] = {0x52, 0xff, 0x15, 0x7c, 0xd1, 0x51, 0x00, 0xa1};
    const BYTE skipped[] = {0x52, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0xa1};
    int old_skip_intro = cfg.skip_intro;
    cfg.skip_intro = 0;
    install_skip_intro(code + 1);
    CHECK(!memcmp(code, original, sizeof code));
    cfg.skip_intro = 1;
    code[3] = 0x80; /* Different call target. */
    install_skip_intro(code + 1);
    CHECK_I(code[1], 0xff);
    CHECK_I(code[3], 0x80);
    code[3] = original[3];
    install_skip_intro(code + 1);
    CHECK(!memcmp(code, skipped, sizeof code));
    cfg.skip_intro = old_skip_intro;
}

TEST(t_log_memory) {
    fflush(g_log); long before = ftell(g_log);
    log_memory("test");
    fflush(g_log);
    CHECK(ftell(g_log) > before + 40);          /* one line with the numbers was written */
}

static int rLoadUpd;
static BYTE __fastcall rec_LoadUpd(void *self, void *edx) { (void)self; (void)edx; rLoadUpd++; return 7; }
TEST(t_loading) {
    /* stack scan */
    UINT_PTR st[6] = {1, 2, SH3_LOADSCREEN_CALL2 + 6, 4, 5, 6};
    CHECK(stack_has(st, st + 6, k_ldRet, 2));
    CHECK(!stack_has(st, st + 2, k_ldRet, 2));
    /* frame limit decision: 10 fps = one shown per qpf/10 ticks */
    cfg.ld_max_fps = 10;
    LONGLONG f = g_qpf.QuadPart, t0 = 1000;
    CHECK_I(loading_skip_at(1, t0), 0);
    CHECK_I(loading_skip_at(1, t0 + f / 20), 1);
    CHECK_I(loading_skip_at(1, t0 + f / 10 - 1), 1);
    CHECK_I(loading_skip_at(1, t0 + f / 10), 0);
    CHECK_I(g_ldShown, 2); CHECK_I(g_ldSkipped, 2);
    CHECK_I(loading_skip_at(0, t0 + f / 10 + 1), 0);   /* a game frame ends the run */
    CHECK_I(g_ldShown, 0); CHECK_I(g_ldSkipped, 0);
    CHECK_I(loading_skip_at(1, t0 - 5), 0);            /* clock went backwards: show */
    /* SkipLoadingFrameDraw: an update is run only when its frame would be shown */
    g_ldLast = 0;
    CHECK_I(loading_frame_due_at(t0), 1);              /* nothing shown yet */
    g_ldLast = t0;
    CHECK_I(loading_frame_due_at(t0 + f / 20), 0);
    CHECK_I(loading_frame_due_at(t0 + f / 10), 1);
    CHECK_I(loading_frame_due_at(t0 - 5), 1);
    cfg.ld_max_fps = 0; CHECK_I(loading_frame_due_at(t0 + 1), 1); cfg.ld_max_fps = 10;
    {
        LARGE_INTEGER nw; QueryPerformanceCounter(&nw);
        SET_ORIG(o_LoadUpdA, rec_LoadUpd); SET_ORIG(o_LoadUpdB, rec_LoadUpd);
        rLoadUpd = 0; g_ldNotDrawn = 0;
        g_ldLast = nw.QuadPart;                         /* just shown: the next updates are not run */
        CHECK_I(h_LoadUpdA(NULL, NULL), 1); CHECK_I(h_LoadUpdB(NULL, NULL), 1);
        CHECK_I(rLoadUpd, 0); CHECK_I(g_ldNotDrawn, 2);
        g_ldLast = nw.QuadPart - f;                     /* a second ago: run */
        CHECK_I(h_LoadUpdA(NULL, NULL), 7); CHECK_I(h_LoadUpdB(NULL, NULL), 7);
        CHECK_I(rLoadUpd, 2);
        g_ldNotDrawn = 0; g_ldLast = 0;
    }
    /* the call sites are not in this exe: the limit switches itself off */
    CHECK_I(loading_skip_present(), 0); CHECK_I(g_ldCheck, 0);
    /* through Present: a loading-screen return address on the stack (in this frame, above Present's) */
    g_dev = &fakeDev; g_hwnd = g_testWnd; g_ldCheck = 1; g_ldLast = 0;
    SET_ORIG(o_Present, rec_Present); SET_ORIG(o_Clear, rec_Clear); SET_ORIG(o_SetViewport, rec_SetViewport);
    rPR.calls = 0;
    h_Present(&fakeDev, NULL, NULL, NULL, NULL);       /* no marker: shown */
    h_Present(&fakeDev, NULL, NULL, NULL, NULL);
    CHECK_I(rPR.calls, 2);
    volatile UINT_PTR marker[2] = {SH3_LOADSCREEN_CALL1 + 6, 0};
    CHECK_I(h_Present(&fakeDev, NULL, NULL, NULL, NULL), D3D_OK);   /* first loading frame: shown */
    CHECK_I(h_Present(&fakeDev, NULL, NULL, NULL, NULL), D3D_OK);   /* right after it: skipped */
    CHECK_I(rPR.calls, 3);
    cfg.ld_max_fps = 0; g_ldLast = 0;
    h_Present(&fakeDev, NULL, NULL, NULL, NULL); h_Present(&fakeDev, NULL, NULL, NULL, NULL);
    CHECK_I(rPR.calls, 5);                             /* limit off */
    marker[0] = 0; (void)marker[1];
    /* texture format table: Kernel's two rows (uncompressed, DXT) */
    DWORD fmt[2 * TEX_FMT_ROW], want[2 * TEX_FMT_ROW];
    for (int i = 0; i < TEX_FMT_ROW; i++) fmt[i] = fmt[TEX_FMT_ROW + i] = 0x40 + i;
    for (int i = 0; i < 12; i++) { fmt[i] = k_texFmtRow0[i]; fmt[TEX_FMT_ROW + i] = k_texFmtRow1[i]; }
    memcpy(want, fmt, sizeof fmt);
    for (int i = 1; i < 12; i++) want[TEX_FMT_ROW + i] = k_texFmtFull[i];
    CHECK_I(fmt[TEX_FMT_ROW + 1], D3DFMT_DXT1); CHECK_I(want[TEX_FMT_ROW + 1], D3DFMT_A8R8G8B8);
    CHECK_I(want[TEX_FMT_ROW + 3], D3DFMT_A8R8G8B8);   /* DXT3 class: not A4R4G4B4 (posterised) */
    CHECK_I(want[TEX_FMT_ROW + 5], D3DFMT_A8R8G8B8); CHECK_I(want[TEX_FMT_ROW + 11], D3DFMT_A8L8);
    CHECK_I(want[TEX_FMT_ROW + 9], D3DFMT_A8R8G8B8); CHECK_I(want[TEX_FMT_ROW], 0x6e);
    for (int i = 1; i < 12; i++) CHECK(want[TEX_FMT_ROW + i] != D3DFMT_A4R4G4B4 && want[TEX_FMT_ROW + i] != D3DFMT_R5G6B5);
    /* only formats Kernel's format chooser (0x1001b010) handles: X8R8G8B8 made it return 0 and crashed the loader */
    for (int i = 1; i < 12; i++) {
        DWORD f = want[TEX_FMT_ROW + i];
        CHECK(f == D3DFMT_A8R8G8B8 || f == D3DFMT_A8 || f == D3DFMT_L8 || f == D3DFMT_A8L8);
    }
    CHECK_I(tex_formats_patch(fmt), 1);
    CHECK(!memcmp(fmt, want, sizeof fmt));
    CHECK_I(tex_formats_patch(fmt), 1);                /* again: already patched */
    CHECK(!memcmp(fmt, want, sizeof fmt));
    fmt[3] = D3DFMT_A8R8G8B8;                          /* a table that isn't Kernel's: left alone */
    fmt[TEX_FMT_ROW + 2] = D3DFMT_DXT1;
    DWORD before[2 * TEX_FMT_ROW]; memcpy(before, fmt, sizeof fmt);
    CHECK_I(tex_formats_patch(fmt), 0);
    CHECK(!memcmp(fmt, before, sizeof fmt));
    /* install: off by config, then on through g_kernel + KERNEL_TEX_FORMATS */
    static DWORD fakeKernel[(KERNEL_TEX_FORMATS / 4) + 2 * TEX_FMT_ROW];
    DWORD *kt = fakeKernel + KERNEL_TEX_FORMATS / 4;
    memcpy(kt, want, sizeof want);
    for (int i = 1; i < 12; i++) kt[TEX_FMT_ROW + i] = k_texFmtRow1[i];
    UINT_PTR savedK = g_kernel; g_kernel = (UINT_PTR)fakeKernel;
    cfg.ld_no_tex_compression = 0; install_texture_formats();
    CHECK_I(kt[TEX_FMT_ROW + 1], D3DFMT_DXT1);
    cfg.ld_no_tex_compression = 1; install_texture_formats();
    CHECK(!memcmp(kt, want, sizeof want));
    g_kernel = savedK;
}

/* fake object tree for FastLateBinding: nodes with id, next sibling and one child list */
typedef struct FNode { void **vt; struct FNode *next; int pad; DWORD lo, hi; struct FNode *child; } FNode;
static void *__fastcall fn_sweep(FNode *n, void *edx, void **visitor, unsigned p) {
    (void)edx;
    typedef int (__fastcall *Msg)(void *, void *, int, void *, int);
    for (FNode *c = n->child; c; c = c->next) {
        int r = ((Msg)((void **)visitor[0])[3])(visitor, NULL, (int)p, c, 0);
        if (r) return (void *)(UINT_PTR)r;
    }
    return NULL;
}
static void *fnVt[8] = {0, 0, 0, 0, (void *)fn_sweep, 0, 0, 0};
static FNode *fn_new(DWORD lo, DWORD hi) { FNode *n = calloc(1, sizeof *n); n->vt = fnVt; n->lo = lo; n->hi = hi; return n; }
/* reference: the original search order (pre-order, deep or flat) */
static FNode *ref_find(FNode *list, DWORD lo, DWORD hi, int deep) {
    for (FNode *n = list; n; n = n->next) {
        if (n->lo == lo && n->hi == hi) return n;
        if (deep) { FNode *r = ref_find(n->child, lo, hi, 1); if (r) return r; }
    }
    return NULL;
}
static FNode *g_refLists[4];
static int rGF, rFB;
static void *__cdecl rec_GlobalFind(DWORD *id) {
    rGF++;
    for (int i = 0; i < 4; i++) { FNode *r = ref_find(g_refLists[i], id[0], id[1], 1); if (r) return r; }
    return NULL;
}
static void *__fastcall rec_FindByID(void *self, void *edx, DWORD lo, DWORD hi, BYTE deep) {
    (void)edx; rFB++; return ref_find((FNode *)self, lo, hi, deep);
}
TEST(t_fast_binding) {
    cfg.ld_fast_binding = 1;
    srand(7);
    /* four global lists, two levels deep, with duplicate IDs across lists and levels */
    FNode *all[2000]; int na = 0;
    for (int l = 0; l < 4; l++) {
        FNode *head = NULL;
        for (int i = 0; i < 60; i++) {
            FNode *n = fn_new(1 + rand() % 400, 1 + rand() % 3); all[na++] = n;
            for (int c = 0; c < 4; c++) { FNode *k = fn_new(1 + rand() % 400, 1 + rand() % 3); all[na++] = k; k->next = n->child; n->child = k; }
            n->next = head; head = n;
        }
        g_refLists[l] = head;
    }
    static void *heads[4];
    for (int l = 0; l < 4; l++) { heads[l] = g_refLists[l]; g_globalLists[l] = &heads[l]; }
    SET_ORIG(o_GlobalFind, rec_GlobalFind); SET_ORIG(o_FindByID, rec_FindByID);
    g_idxBroken = 0;
    /* outside SolveLateBindings: always the original */
    DWORD id[2] = {5, 1};
    rGF = 0;
    CHECK(h_GlobalFind(id) == rec_GlobalFind(id)); CHECK_I(rGF, 2);
    /* inside: first SLB_MIN_LOOKUPS go to the original, then the index must give the same answers */
    g_slbIndexing = 1; g_slbLookups = 0; idx_invalidate();
    int bad = 0, nonnull = 0;
    for (int q = 0; q < 3000; q++) {
        DWORD k[2] = {1 + rand() % 420, 1 + rand() % 3};
        void *want = rec_GlobalFind(k), *got = h_GlobalFind(k);
        if (want != got) bad++;
        if (got) nonnull++;
    }
    CHECK_I(bad, 0); CHECK(nonnull > 1000);
    CHECK(g_lbStats.indexed > 2900);
    /* scoped (flat) lookups: per head, first in list order; deep lookups pass through */
    bad = 0;
    for (int q = 0; q < 3000; q++) {
        FNode *h = g_refLists[rand() % 4]; DWORD lo = 1 + rand() % 420, hi = 1 + rand() % 3;
        if ((void *)ref_find(h, lo, hi, 0) != h_FindByID((BYTE *)h, NULL, lo, hi, 0)) bad++;
    }
    CHECK_I(bad, 0);
    rFB = 0; h_FindByID((BYTE *)g_refLists[0], NULL, 3, 1, 1); CHECK_I(rFB, 1);
    rFB = 0; h_FindByID((BYTE *)g_refLists[0], NULL, 0, 1, 0); CHECK_I(rFB, 1);   /* zero ID part */
    /* a new object (constructor stub bumps the epoch) is found after the rebuild */
    FNode *n = fn_new(999, 2); n->next = g_refLists[1]->next; g_refLists[1]->next = n;
    DWORD nid[2] = {999, 2};
    unsigned rb = g_lbStats.rebuilds;
    g_lbMisses = 0;                                     /* keep the miss sample away from this lookup */
    CHECK(h_GlobalFind(nid) == NULL);                   /* stale index without the epoch bump */
    cfg.ld_fast_binding = 2;                            /* check mode: the game's answer, mismatch counted */
    CHECK(h_GlobalFind(nid) == rec_GlobalFind(nid) && h_GlobalFind(nid) != NULL);
    CHECK_I(g_lbStats.mismatches, 2);
    unsigned mm = g_lbStats.mismatches;
    CHECK(h_FindByID((BYTE *)g_refLists[0], NULL, 5, 1, 0) == ref_find(g_refLists[0], 5, 1, 0));
    CHECK_I(g_lbStats.mismatches, mm);                  /* fresh scope entry: no mismatch */
    cfg.ld_fast_binding = 1;
    CHECK_I(rb, g_lbStats.rebuilds);
    g_objEpoch++;
    CHECK(h_GlobalFind(nid) == rec_GlobalFind(nid));
    CHECK_I(g_lbStats.rebuilds, rb + 1);

    /* An object deleted without the epoch stubs seeing it (Kernel's inlined destructors): the index still has it,
       but every hit is confirmed with the game's lookup, so the game's answer comes back and the index is dropped. */
    FNode *gone = fn_new(777, 3), *other = fn_new(777, 3);
    gone->next = g_refLists[2]->next; g_refLists[2]->next = gone;
    g_objEpoch++;
    DWORD gid[2] = {777, 3};
    CHECK(h_GlobalFind(gid) == gone);                   /* index built with it, confirmed */
    g_refLists[2]->next = gone->next;                   /* "deleted": unlinked, no epoch bump */
    unsigned sh = g_lbStats.staleHits, rb2 = g_lbStats.rebuilds;
    CHECK(h_GlobalFind(gid) == NULL);                   /* the game's answer, not the freed node */
    CHECK_I(g_lbStats.staleHits, sh + 1);
    CHECK_I(g_lbStats.rebuilds, rb2 + 1);
    CHECK(h_GlobalFind(gid) == NULL);                   /* index rebuilt here */
    other->next = g_refLists[3]->next; g_refLists[3]->next = other;   /* a different live object, same ID */
    CHECK(h_GlobalFind(gid) == NULL);                   /* the index doesn't know it yet (no epoch bump) ... */
    g_lbMisses = LB_MISS_SAMPLE - 1;                    /* ... but a sampled miss asks the game */
    unsigned wm = g_lbStats.wrongMisses;
    CHECK(h_GlobalFind(gid) == other);
    CHECK_I(g_lbStats.wrongMisses, wm + 1);
    /* scoped: stale hit on a flat list */
    FNode *sg = fn_new(888, 1); sg->next = g_refLists[0]->next; g_refLists[0]->next = sg;
    g_objEpoch++;
    CHECK(h_FindByID((BYTE *)g_refLists[0], NULL, 888, 1, 0) == sg);
    g_refLists[0]->next = sg->next;
    sh = g_lbStats.staleHits;
    CHECK(h_FindByID((BYTE *)g_refLists[0], NULL, 888, 1, 0) == NULL);
    CHECK_I(g_lbStats.staleHits, sh + 1);
    g_refLists[3]->next = other->next;
    free(gone); free(other); free(sg);
    g_slbIndexing = 0;
    for (int i = 0; i < na; i++) free(all[i]);
    free(n);
}

static struct { int calls; RECT sr; int hasSr; D3DTEXTUREFILTERTYPE f; } rSR;
static HRESULT WINAPI rec_StretchRect(IDirect3DDevice9 *d, IDirect3DSurface9 *s, const RECT *sr, IDirect3DSurface9 *ds, const RECT *dr, D3DTEXTUREFILTERTYPE f) {
    (void)d; (void)s; (void)ds; (void)dr; rSR.calls++; rSR.hasSr = sr != NULL; if (sr) rSR.sr = *sr; rSR.f = f; return S_OK;
}
TEST(t_sun_probe) {
    ws_setup(); cfg.fix_sun_probe = 1; g_dev = &fakeDev; g_bbSurf = (IDirect3DSurface9 *)&fsBB;
    SET_ORIG(o_StretchRect, rec_StretchRect);
    RECT sr = {100, 1300, 132, 1332}, dr = {0, 0, 32, 32};
    h_StretchRect(&fakeDev, (IDirect3DSurface9 *)&fsBB, &sr, (IDirect3DSurface9 *)&fsProbe, &dr, D3DTEXF_POINT);
    CHECK_I(rSR.sr.left, 179); CHECK_I(rSR.sr.right, 236); CHECK_I(rSR.sr.top, 1254); CHECK_I(rSR.sr.bottom, 1296);
    CHECK_I(rSR.f, D3DTEXF_LINEAR);
    CHECK_I(g_probeRemapped, 1);
    /* copy from another surface (render target): untouched, marks the count as unscaled */
    h_StretchRect(&fakeDev, (IDirect3DSurface9 *)&fsOther, &sr, (IDirect3DSurface9 *)&fsProbe, &dr, D3DTEXF_POINT);
    CHECK_I(rSR.sr.left, 100); CHECK_I(rSR.f, D3DTEXF_POINT); CHECK_I(g_probeRemapped, 0);
    /* destination too big: untouched */
    h_StretchRect(&fakeDev, (IDirect3DSurface9 *)&fsBB, &sr, (IDirect3DSurface9 *)&fsOther, &dr, D3DTEXF_POINT);
    CHECK_I(rSR.sr.left, 100);
    /* scaled output: uniform scale realH/gameH */
    cfg.widescreen = 0; g_realW = 2560; g_realH = 1440;
    h_StretchRect(&fakeDev, (IDirect3DSurface9 *)&fsBB, &sr, (IDirect3DSurface9 *)&fsProbe, NULL, D3DTEXF_POINT);
    CHECK_I(rSR.sr.left, 133); CHECK_I(rSR.sr.right, 176); CHECK_I(rSR.sr.top, 1254); CHECK_I(rSR.sr.bottom, 1296);
    cfg.fix_sun_probe = 0;
    h_StretchRect(&fakeDev, (IDirect3DSurface9 *)&fsBB, &sr, (IDirect3DSurface9 *)&fsProbe, NULL, D3DTEXF_POINT);
    CHECK_I(rSR.sr.left, 100);
}

/* ScaleParticles: the particle program's tokens (vs_1_1, from Particles.act's "ParticlesProgram", reduced to the two
   instructions that matter: mul r7.x, c7.w, r7.z / mov oPts, r6.x) and the constant scaling. */
static const DWORD k_ptShader[] = {0xfffe0101, 0x00000005, 0x80010007, 0xa0ff0007, 0x80aa0007,
                                   0x00000001, 0xc0010002, 0x80000006, 0x0000ffff};
static struct { int calls; UINT start, count; float c7w, c6x; float max, min; int states; } rPT;
static HRESULT WINAPI rec_SetVSConst(IDirect3DDevice9 *d, UINT start, const float *v, UINT count) {
    (void)d; rPT.calls++; rPT.start = start; rPT.count = count;
    if (start <= 7 && start + count > 7) { rPT.c7w = v[(7 - start) * 4 + 3]; rPT.c6x = start <= 6 ? v[(6 - start) * 4] : 0; }
    return S_OK;
}
static HRESULT WINAPI rec_PtRS(IDirect3DDevice9 *d, D3DRENDERSTATETYPE s, DWORD v) {
    (void)d; rPT.states++;
    if (s == D3DRS_POINTSIZE_MAX) rPT.max = pt_f(v);
    if (s == D3DRS_POINTSIZE_MIN) rPT.min = pt_f(v);
    return S_OK;
}
static HRESULT WINAPI rec_SetVS(IDirect3DDevice9 *d, IDirect3DVertexShader9 *s) { (void)d; (void)s; return S_OK; }
/* the device state pt_scale/pt_current read */
static struct { IDirect3DVertexShader9 *vs; IDirect3DSurface9 *rt; D3DVIEWPORT9 vp; } fPT;
static HRESULT WINAPI fd_GetVertexShader(IDirect3DDevice9 *d, IDirect3DVertexShader9 **s) { (void)d; *s = fPT.vs; return S_OK; }
static HRESULT WINAPI fd_GetRenderTarget(IDirect3DDevice9 *d, DWORD i, IDirect3DSurface9 **s) { (void)d; (void)i; *s = fPT.rt; return S_OK; }
static HRESULT WINAPI fd_GetViewport(IDirect3DDevice9 *d, D3DVIEWPORT9 *v) { (void)d; *v = fPT.vp; return S_OK; }
static HRESULT WINAPI fd_GetRenderState(IDirect3DDevice9 *d, D3DRENDERSTATETYPE s, DWORD *v) { (void)d; (void)s; *v = 0; return S_OK; }
static ULONG WINAPI fvs_Release(IDirect3DVertexShader9 *s) { (void)s; return 1; }
static IDirect3DVertexShader9Vtbl fakeVsVt;
static IDirect3DVertexShader9 fakeVsProg = {&fakeVsVt}, fakeVsOther = {&fakeVsVt};
static void pt_vp(DWORD x, DWORD y, DWORD w, DWORD h) { fPT.vp.X = x; fPT.vp.Y = y; fPT.vp.Width = w; fPT.vp.Height = h; }
static HRESULT WINAPI rec_SetRT(IDirect3DDevice9 *d, DWORD i, IDirect3DSurface9 *s) { (void)d; (void)i; (void)s; return S_OK; }
TEST(t_scale_particles) {
    /* recognition */
    CHECK_I(pt_is_particle_shader(k_ptShader), 1);
    DWORD noPts[9]; memcpy(noPts, k_ptShader, sizeof noPts); noPts[6] = 0x80010006;   /* mov r6.x instead of oPts */
    CHECK_I(pt_is_particle_shader(noPts), 0);
    DWORD otherC[9]; memcpy(otherC, k_ptShader, sizeof otherC); otherC[3] = 0xa0ff0008;   /* c8.w */
    CHECK_I(pt_is_particle_shader(otherC), 0);
    DWORD ps[9]; memcpy(ps, k_ptShader, sizeof ps); ps[0] = 0xffff0101;                 /* a pixel shader */
    CHECK_I(pt_is_particle_shader(ps), 0);
    /* the needed tokens only inside a comment block: not a match */
    const DWORD comment[] = {0xfffe0101, 0x0003fffe, 0xc0010002, 0xa0ff0007, 0x00000000, 0x0000ffff};
    CHECK_I(pt_is_particle_shader(comment), 0);
    CHECK_I(pt_is_particle_shader(NULL), 0);

    /* scaling: c7.w and the point size limits follow the device's render target and viewport (widescreen 3440x1440
       real, 1920x1080 game: full viewport 3440/1920, any other 1440/1080) */
    cfg.scale_particles = 1; g_dev = &fakeDev; memset(&rPT, 0, sizeof rPT);
    fakeVsVt.Release = fvs_Release;
    fakeDevVt.GetVertexShader = fd_GetVertexShader; fakeDevVt.GetRenderTarget = fd_GetRenderTarget;
    fakeDevVt.GetViewport = fd_GetViewport; fakeDevVt.GetRenderState = fd_GetRenderState;
    SET_ORIG(o_SetVertexShaderConstantF, rec_SetVSConst); SET_ORIG(o_PtSetRenderState, rec_PtRS); SET_ORIG(o_SetVertexShader, rec_SetVS);
    IDirect3DVertexShader9 *prog = &fakeVsProg, *other = &fakeVsOther;
    g_ptShaderCount = 1; g_ptShaders[0] = prog; g_ptGameMax = 64.0f; g_ptGameMin = 1.0f; g_ptCapsMax = 8192.0f;
    ws_setup(); g_bbSurf = (IDirect3DSurface9 *)&fsBB;
    const float full = 3440.0f / 1920.0f, part = 1440.0f / 1080.0f;
    fPT.vs = prog; fPT.rt = (IDirect3DSurface9 *)&fsBB; pt_vp(0, 0, 3440, 1440);
    float regs[44 * 4];
    for (int i = 0; i < 44 * 4; i++) regs[i] = (float)i;
    g_vpScale = 1.0f;   /* a stale tracked scale does not matter */
    h_SetVertexShaderConstantF(&fakeDev, 0, regs, 44);
    CHECK_F(rPT.c7w, 31.0f * full); CHECK_F(rPT.c6x, 24.0f); CHECK_F(regs[31], 31.0f);   /* caller's array untouched */
    CHECK_F(rPT.max, 64.0f * full); CHECK_F(rPT.min, full);
    /* a partial viewport (event camera, the centred 16:9 cameras): uniform scale */
    pt_vp(440, 0, 2560, 1440);
    h_SetVertexShaderConstantF(&fakeDev, 0, regs, 44);
    CHECK_F(rPT.c7w, 31.0f * part);
    /* another render target: the game's size, unscaled, limits back at the game's */
    fPT.rt = (IDirect3DSurface9 *)&fsProbe;
    h_SetVertexShaderConstantF(&fakeDev, 0, regs, 44);
    CHECK_F(rPT.c7w, 31.0f); CHECK_F(rPT.max, 64.0f);
    fPT.rt = (IDirect3DSurface9 *)&fsBB; pt_vp(0, 0, 3440, 1440);
    /* another shader current on the device: passed through */
    fPT.vs = other;
    h_SetVertexShaderConstantF(&fakeDev, 0, regs, 44);
    CHECK_F(rPT.c7w, 31.0f);
    fPT.vs = NULL;
    h_SetVertexShaderConstantF(&fakeDev, 0, regs, 44);
    CHECK_F(rPT.c7w, 31.0f);
    /* ...and c7 rescaled when the particle program is set next (the game uploads the block before the program) */
    int calls = rPT.calls;
    h_SetVertexShader(&fakeDev, prog);
    CHECK_I(rPT.calls, calls + 1); CHECK_I(rPT.start, 7); CHECK_I(rPT.count, 1); CHECK_F(rPT.c7w, 31.0f * full);
    CHECK_I(g_ptLateBlocks, 1);
    h_SetVertexShader(&fakeDev, prog);                 /* once only */
    CHECK_I(rPT.calls, calls + 1);
    fPT.vs = other;                                    /* a block followed by another shader: dropped */
    h_SetVertexShaderConstantF(&fakeDev, 0, regs, 44);
    calls = rPT.calls;
    h_SetVertexShader(&fakeDev, other);
    h_SetVertexShader(&fakeDev, prog);
    CHECK_I(rPT.calls, calls);
    fPT.vs = prog;                                     /* a block with the program current: no rescale later */
    h_SetVertexShaderConstantF(&fakeDev, 0, regs, 44);
    calls = rPT.calls;
    h_SetVertexShader(&fakeDev, prog);
    CHECK_I(rPT.calls, calls);
    fPT.vs = NULL;
    /* another upload while the program is current (only the 44-register block is the particles'): passed through */
    fPT.vs = prog;
    h_SetVertexShaderConstantF(&fakeDev, 8, regs, 4);
    CHECK_I(rPT.start, 8);
    h_SetVertexShaderConstantF(&fakeDev, 7, regs, 1);
    CHECK_F(rPT.c7w, 3.0f);
    h_SetVertexShaderConstantF(&fakeDev, 0, regs, 8);
    CHECK_F(rPT.c7w, 31.0f);
    /* the limits are written at every upload, even when unchanged (state blocks can change them behind our back) */
    int writes = rPT.states;
    h_SetVertexShaderConstantF(&fakeDev, 0, regs, 44);
    h_SetVertexShaderConstantF(&fakeDev, 0, regs, 44);
    CHECK_I(rPT.states, writes + 4);
    /* the game's own limit, scaled for the device's viewport and capped at the device's MaxPointSize */
    g_ptCapsMax = 150.0f;
    h_PtSetRenderState(&fakeDev, D3DRS_POINTSIZE_MAX, pt_dw(100.0f));
    CHECK_F(g_ptGameMax, 100.0f); CHECK_F(rPT.max, 150.0f);
    g_ptCapsMax = 8192.0f;
    h_PtSetRenderState(&fakeDev, D3DRS_POINTSIZE_MAX, pt_dw(100.0f));
    CHECK_F(rPT.max, 100.0f * full);
    /* no bigger backbuffer: nothing scaled */
    g_realW = 0; g_realH = 0;
    h_SetVertexShaderConstantF(&fakeDev, 0, regs, 44);
    CHECK_F(rPT.c7w, 31.0f); CHECK_F(rPT.max, 100.0f);
    ws_setup();
    /* other render states pass through */
    int before = rPT.states;
    h_PtSetRenderState(&fakeDev, D3DRS_ZENABLE, 1);
    CHECK_I(rPT.states, before + 1);
    /* SetRenderTarget resets the viewport to the whole target: the backbuffer gives the full mapping, others 1 */
    SET_ORIG(o_SetRenderTarget, rec_SetRT);
    ws_setup(); g_bbSurf = (IDirect3DSurface9 *)&fsBB;
    h_SetRenderTarget(&fakeDev, 0, (IDirect3DSurface9 *)&fsProbe);
    CHECK_F(g_vpScale, 1.0f); CHECK_I(g_rtIsBB, 0);
    h_SetRenderTarget(&fakeDev, 0, (IDirect3DSurface9 *)&fsBB);
    CHECK_F(g_vpScale, 3440.0f / 1920.0f); CHECK_I(g_rtIsBB, 1);
    h_SetRenderTarget(&fakeDev, 1, (IDirect3DSurface9 *)&fsProbe);   /* other slots: no change */
    CHECK_F(g_vpScale, 3440.0f / 1920.0f);
    g_realW = 0; g_realH = 0;                                          /* same size as the game: 1 */
    h_SetRenderTarget(&fakeDev, 0, (IDirect3DSurface9 *)&fsBB);
    CHECK_F(g_vpScale, 1.0f);
    g_ptShaderCount = 0; g_ptPending = 0; g_ptLateBlocks = 0; g_vpScale = 1.0f;
}

static unsigned __fastcall rec_QueryPoll(void *q, void *edx) { (void)edx; return *(unsigned *)((BYTE *)q + 0x2c); }
static void __fastcall rec_QueryStop(void *q, void *edx) { (void)q; (void)edx; }
TEST(t_sun_count) {
    ws_setup(); cfg.sun_count_scale = 1; g_probeRemapped = 1;
    SET_ORIG(o_QueryPoll, rec_QueryPoll);
    SET_ORIG(o_QueryStop, rec_QueryStop);
    BYTE q[0x40] = {0};
    *(void **)(q + 0x28) = q; *(unsigned *)(q + 0x2c) = 1000;
    CHECK_I(h_QueryPoll(q, NULL), 563);          /* 1000 * (1080/1440)^2 */
    *(unsigned *)(q + 0x2c) = 0xffffffffu;
    CHECK_I(h_QueryPoll(q, NULL), 0xffffffffu);
    *(unsigned *)(q + 0x2c) = 1000; g_probeRemapped = 0;
    CHECK_I(h_QueryPoll(q, NULL), 1000);
    g_probeRemapped = 1; *(unsigned *)(q + 0x2c) = 2000;
    h_QueryStop(q, NULL);
    CHECK_I(*(unsigned *)(q + 0x2c), 1125);
    cfg.sun_count_scale = 0; *(unsigned *)(q + 0x2c) = 2000;
    h_QueryStop(q, NULL);
    CHECK_I(*(unsigned *)(q + 0x2c), 2000);
}

TEST(t_ws_enter_leave) {
    D3DPRESENT_PARAMETERS p = {0};
    UINT vw, vh;
    p.BackBufferWidth = 1920; p.BackBufferHeight = 1080;
    cfg.widescreen = 1;
    ws_enter(&p, &vw, &vh);
    CHECK_I(p.BackBufferWidth, 3440); CHECK_I(p.BackBufferHeight, 1440); CHECK_I(vw, 1920);
    ws_leave(&p, vw, vh, S_OK);
    CHECK_I(p.BackBufferWidth, 1920); CHECK_I(g_realW, 3440); CHECK_I(g_realH, 1440);
    g_realW = g_realH = 0;
    SetRect(&g_mon, 0, 0, 1920, 1080);           /* 16:9 monitor: widescreen changes nothing and turns itself off */
    ws_enter(&p, &vw, &vh);
    CHECK_I(p.BackBufferWidth, 1920); CHECK_I(cfg.widescreen, 0);
    ws_leave(&p, vw, vh, S_OK);
    CHECK_I(g_realW, 0);
    SetRect(&g_mon, 0, 0, 2560, 1440);           /* bigger 16:9 monitor: OutputWidth/Height=-1 count although it was on */
    cfg.widescreen = 1; cfg.out_w = -1; cfg.out_h = -1;
    ws_enter(&p, &vw, &vh);
    CHECK_I(p.BackBufferWidth, 2560); CHECK_I(p.BackBufferHeight, 1440); CHECK_I(cfg.widescreen, 0);
    ws_leave(&p, vw, vh, E_FAIL);
    p.BackBufferWidth = 1024; p.BackBufferHeight = 768;   /* stock's 4:3 layout on it: widened */
    cfg.widescreen = 1;
    ws_enter(&p, &vw, &vh);
    CHECK_I(p.BackBufferWidth, 2560); CHECK_I(p.BackBufferHeight, 1440); CHECK_I(cfg.widescreen, 1);
    ws_leave(&p, vw, vh, E_FAIL);
    p.BackBufferWidth = 1920; p.BackBufferHeight = 1080;
    SetRect(&g_mon, 0, 0, 3440, 1440);
    cfg.widescreen = 0; cfg.out_w = -1; cfg.out_h = -1;    /* largest 16:9 that fits */
    ws_enter(&p, &vw, &vh);
    CHECK_I(p.BackBufferWidth, 2560); CHECK_I(p.BackBufferHeight, 1440);
    ws_leave(&p, vw, vh, E_FAIL);                 /* failed call: size not taken over */
    CHECK_I(g_realW, 0); CHECK_I(p.BackBufferWidth, 1920);
    cfg.supersample = 2;
    ws_enter(&p, &vw, &vh);
    CHECK_I(p.BackBufferWidth, 5120); CHECK_I(p.BackBufferHeight, 2880); CHECK_I(g_ssActive, 2);
    ws_leave(&p, vw, vh, S_OK);
    cfg.supersample = 1; cfg.out_w = 2400; cfg.out_h = 1350;
    ws_enter(&p, &vw, &vh);
    CHECK_I(p.BackBufferWidth, 2400); CHECK_I(p.BackBufferHeight, 1350);
    ws_leave(&p, vw, vh, S_OK);
    cfg.out_w = cfg.out_h = 0;
    ws_enter(&p, &vw, &vh);
    CHECK_I(p.BackBufferWidth, 1920);
    ws_leave(&p, vw, vh, S_OK);
}

TEST(t_present_params) {
    D3DPRESENT_PARAMETERS p = {0};
    p.BackBufferWidth = 1024; p.BackBufferHeight = 768; p.Windowed = FALSE; p.FullScreen_RefreshRateInHz = 60;
    p.SwapEffect = D3DSWAPEFFECT_DISCARD;
    g_hwnd = g_testWnd;
    cfg.disp_w = 1920; cfg.disp_h = 1080;
    display_size(&p);
    CHECK_I(p.BackBufferWidth, 1920); CHECK_I(p.BackBufferHeight, 1080);
    force_pp(&p);
    CHECK_I(p.Windowed, TRUE); CHECK_I(p.FullScreen_RefreshRateInHz, 0); CHECK_I(p.SwapEffect, D3DSWAPEFFECT_COPY);
    CHECK(p.hDeviceWindow == g_testWnd);
    p.MultiSampleType = D3DMULTISAMPLE_4_SAMPLES; p.SwapEffect = D3DSWAPEFFECT_DISCARD;
    force_pp(&p);
    CHECK_I(p.SwapEffect, D3DSWAPEFFECT_DISCARD);
    cfg.disp_w = 0;
    p.BackBufferWidth = 1024;
    display_size(&p);
    CHECK_I(p.BackBufferWidth, 1024);
    CHECK(is_game_pp(g_testWnd, NULL));
    CHECK(is_game_pp((HWND)0x1234, &p));        /* hDeviceWindow is the game window */
    p.hDeviceWindow = NULL;
    CHECK(!is_game_pp((HWND)0x1234, &p));
}

static struct { int calls; D3DMATRIX m; } rST;
static HRESULT WINAPI rec_SetTransform(IDirect3DDevice9 *d, D3DTRANSFORMSTATETYPE t, const D3DMATRIX *m) { (void)d; (void)t; rST.calls++; rST.m = *m; return S_OK; }
TEST(t_loading_screen) {
    g_dev = &fakeDev; SET_ORIG(o_SetTransform, rec_SetTransform);
    cfg.ls_enabled = 1; cfg.ls_maxscale = 1; cfg.ls_tx = 0.044f; cfg.ls_ty = 0.0205f; cfg.ls_sx = 0.04f; cfg.ls_sy = 0.02f;
    D3DMATRIX ref = {{{2, 0, 0, 0, 0, 3, 0, 0, 0, 0, 1, 0, 0.5f, 0.25f, 0, 1}}}, other = ref;
    other._11 = 7;
    g_stride0 = 24;                              /* a buffer is bound: not the reference */
    h_SetTransform(&fakeDev, D3DTS_PROJECTION, &ref);
    CHECK_F(rST.m._11, 2); CHECK_I(g_lsHave, 0);
    g_stride0 = 0;
    h_SetTransform(&fakeDev, D3DTS_PROJECTION, &ref);
    CHECK_I(g_lsHave, 1);
    CHECK_F(rST.m._11, 2 * 1.875f); CHECK_F(rST.m._22, 3 * 1.40625f); CHECK_F(rST.m._41, 0.044f); CHECK_F(rST.m._42, 0.0205f);
    CHECK_F(rST.m._44, 1);
    h_SetTransform(&fakeDev, D3DTS_PROJECTION, &other);
    CHECK_F(rST.m._11, 7); CHECK_F(rST.m._41, 0.5f);
    g_stride0 = 24;
    h_SetTransform(&fakeDev, D3DTS_PROJECTION, &ref);  /* every later identical projection */
    CHECK_F(rST.m._11, 2 * 1.875f);
    cfg.ls_maxscale = 0;
    h_SetTransform(&fakeDev, D3DTS_PROJECTION, &ref);
    CHECK_F(rST.m._11, 2 * 0.04f); CHECK_F(rST.m._22, 3 * 0.02f);
    h_SetTransform(&fakeDev, D3DTS_VIEW, &ref);
    CHECK_F(rST.m._11, 2);
}

static struct { int calls; DWORD flags; } rSB;
static HRESULT WINAPI rec_CreateSoundBuffer(void *ds, SF_DSBUFFERDESC *d, void **o, void *u) { (void)ds; (void)o; (void)u; rSB.calls++; rSB.flags = d->dwFlags; return S_OK; }
TEST(t_sound_buffer) {
    SET_ORIG(o_CreateSoundBuffer, rec_CreateSoundBuffer);
    SF_DSBUFFERDESC d = {sizeof d, SF_DSBCAPS_STICKYFOCUS | 0x2, 4096, 0, NULL, {0}};
    h_CreateSoundBuffer(NULL, &d, NULL, NULL);
    CHECK_I(rSB.flags, SF_DSBCAPS_GLOBALFOCUS | 0x2);
    CHECK_I(d.dwFlags, SF_DSBCAPS_STICKYFOCUS | 0x2);   /* caller's struct untouched */
    d.dwFlags = SF_DSBCAPS_PRIMARYBUFFER;
    h_CreateSoundBuffer(NULL, &d, NULL, NULL);
    CHECK_I(rSB.flags, SF_DSBCAPS_PRIMARYBUFFER);
    d.dwSize = 20; d.dwFlags = 0x2;                      /* DirectX 7 size */
    h_CreateSoundBuffer(NULL, &d, NULL, NULL);
    CHECK_I(rSB.flags, SF_DSBCAPS_GLOBALFOCUS | 0x2);
    CHECK_I(h_ChangeDisplaySettingsA(NULL, 0), DISP_CHANGE_SUCCESSFUL);
}

TEST(t_mouse_remap) {
    g_hwnd = g_testWnd;
    SET_ORIG(o_ScreenToClient, ScreenToClient); SET_ORIG(o_ClientToScreen, ClientToScreen); SET_ORIG(o_GetClientRect, GetClientRect);
    RECT d;
    CHECK(dest_rect(&d));
    CHECK_I(d.left, 111); CHECK_I(d.right, 1888); CHECK_I(d.top, 0); CHECK_I(d.bottom, 1000);
    POINT p = {999, 500};
    h_ScreenToClient(g_testWnd, &p);
    CHECK_I(p.x, 959); CHECK_I(p.y, 540);
    p.x = 960; p.y = 540;
    h_ClientToScreen(g_testWnd, &p);
    CHECK_I(p.x, 999); CHECK_I(p.y, 500);
    RECT r;
    h_GetClientRect(g_testWnd, &r);
    CHECK_I(r.right, 1920); CHECK_I(r.bottom, 1080);
    g_exeLo = g_exeHi = 0;                       /* calls not from the game exe: real values */
    h_GetClientRect(g_testWnd, &r);
    CHECK_I(r.right, 2000); CHECK_I(r.bottom, 1000);
    p.x = 999; p.y = 500;
    h_ScreenToClient(g_testWnd, &p);
    CHECK_I(p.x, 999);
    g_exeLo = g_testLo; g_exeHi = g_testHi;
    cfg.pillarbox = 0;
    CHECK(dest_rect(&d)); CHECK_I(d.left, 0); CHECK_I(d.right, 2000);
}

/* Mouselook centre on a non-primary monitor: the game's "screen" rect becomes the game monitor. */
TEST(t_intersect_screen) {
    SET_ORIG(o_IntersectRect, IntersectRect);
    RECT keep = g_mon;
    LONG cx = GetSystemMetrics(SM_CXSCREEN), cy = GetSystemMetrics(SM_CYSCREEN);
    RECT scr = {0, 0, cx, cy}, win = {cx + 100, -2, cx + 100 + 2560, 1438}, out;
    SetRect(&g_mon, cx + 100, -2, cx + 100 + 2560, 1438);   /* a monitor right of the primary, 2 px higher */
    CHECK(h_IntersectRect(&out, &win, &scr));
    CHECK(EqualRect(&out, &win));                            /* the game's own result would be empty */
    /* d aliasing the screen rect */
    RECT s2 = scr;
    CHECK(h_IntersectRect(&s2, &win, &s2));
    CHECK(EqualRect(&s2, &win));
    /* any other rect: unchanged */
    RECT other = {0, 0, 100, 100};
    CHECK(!h_IntersectRect(&out, &win, &other));
    /* calls not from the game exe: unchanged */
    g_exeLo = g_exeHi = 0;
    CHECK(!h_IntersectRect(&out, &win, &scr));
    g_exeLo = g_testLo; g_exeHi = g_testHi;
    /* primary monitor: same result as the game's */
    SetRect(&g_mon, 0, 0, cx, cy);
    RECT w2 = {100, 100, 500, 400};
    CHECK(h_IntersectRect(&out, &w2, &scr)); CHECK(EqualRect(&out, &w2));
    g_mon = keep;
}

static struct { int calls; DWORD arg; } rRI;
static void __fastcall rec_ReadInput(void *self, void *edx, DWORD a) { (void)self; (void)edx; rRI.calls++; rRI.arg = a; }
static LRESULT CALLBACK test_wndproc(HWND h, UINT m, WPARAM w, LPARAM l) { return DefWindowProcA(h, m, w, l); }
TEST(t_focus) {
    SET_ORIG(o_ReadInput, rec_ReadInput);
    /* the input read follows the real foreground window, not g_active: a window created without focus that gets it
       without WM_ACTIVATEAPP (g_active stale at 0) still reads input */
    HWND fg = GetForegroundWindow();
    g_hwnd = fg; g_active = 0;
    h_ReadInput(NULL, NULL, 7);
    CHECK_I(rRI.calls, 1); CHECK_I(rRI.arg, 7);
    /* not in front: skipped, even with g_active stale at 1 */
    g_hwnd = fg == g_testWnd ? GetDesktopWindow() : g_testWnd; g_active = 1;
    h_ReadInput(NULL, NULL, 7);
    CHECK_I(rRI.calls, 1);
    /* wndproc: AlwaysActive swallows the deactivation */
    g_hwnd = g_testWnd; g_origWndProc = test_wndproc; cfg.always_active = 1;
    CHECK_I(fix_wndproc(g_testWnd, WM_ACTIVATEAPP, 0, 0), 0);
    CHECK_I(g_active, 0);
    fix_wndproc(g_testWnd, WM_ACTIVATEAPP, 1, 0);
    CHECK_I(g_active, 1);
}

/* Cursor clip follows the real foreground window (fake GetForegroundWindow / ClipCursor, nothing global is clipped). */
static HWND g_fakeFg;
static struct { int calls, nulls; RECT last; } rCC;
static HWND WINAPI fake_fg(void) { return g_fakeFg; }
static BOOL WINAPI rec_ClipCursor(const RECT *r) { rCC.calls++; if (r) rCC.last = *r; else rCC.nulls++; return TRUE; }
static void clip_setup(void) {
    memset(&rCC, 0, sizeof rCC);
    g_clipFg = fake_fg; g_clipSet = rec_ClipCursor;
    g_hwnd = g_testWnd; g_origWndProc = test_wndproc; cfg.clip_cursor = 1;
}
TEST(t_clip_follows_foreground) {
    RECT want;
    clip_setup();
    HWND other = GetDesktopWindow();          /* stands in for the taskbar, another program or a game popup */
    CHECK(clip_rect(&want));
    /* window created while the taskbar has focus: g_active 0, no clip, and nothing released that isn't ours */
    g_active = 0; g_fakeFg = other;
    poll_clip(); apply_clip();
    CHECK_I(rCC.calls, 0);
    /* the game comes to the front without WM_ACTIVATEAPP: the next frame clips, once */
    g_fakeFg = g_testWnd;
    poll_clip();
    CHECK_I(rCC.calls, 1); CHECK_I(rCC.nulls, 0); CHECK(EqualRect(&rCC.last, &want));
    poll_clip(); poll_clip();
    CHECK_I(rCC.calls, 1);                     /* edge-triggered: not every frame */
    CHECK_I(g_active, 0);                      /* the message state is left as it was */
    /* a game-owned popup in front (same thread: no WM_ACTIVATEAPP): released, once */
    g_fakeFg = other;
    poll_clip(); poll_clip();
    CHECK_I(rCC.calls, 2); CHECK_I(rCC.nulls, 1);
    /* popup closed: clipped again */
    g_fakeFg = g_testWnd;
    poll_clip();
    CHECK_I(rCC.calls, 3); CHECK(EqualRect(&rCC.last, &want));
}
TEST(t_clip_events) {
    RECT want;
    clip_setup();
    g_fakeFg = g_testWnd;
    /* WM_ACTIVATEAPP 1 clips even if GetForegroundWindow doesn't show it yet */
    g_fakeFg = GetDesktopWindow();
    fix_wndproc(g_testWnd, WM_ACTIVATEAPP, 1, 0);
    CHECK_I(rCC.calls, 1); CHECK_I(rCC.nulls, 0);
    /* ...and the next frame corrects it if the window really isn't in front */
    poll_clip();
    CHECK_I(rCC.calls, 2); CHECK_I(rCC.nulls, 1);
    g_fakeFg = g_testWnd;
    poll_clip();
    CHECK_I(rCC.calls, 3);
    /* WM_MOVE / WM_SIZE in front: reapplied (forced) */
    fix_wndproc(g_testWnd, WM_MOVE, 0, 0);
    fix_wndproc(g_testWnd, WM_SIZE, 0, 0);
    CHECK_I(rCC.calls, 5); CHECK_I(rCC.nulls, 1);
    /* the picture changes (device reset to another backbuffer size): the next frame clips to the new rect */
    g_bbW = 1000; g_bbH = 1000;
    CHECK(clip_rect(&want));
    poll_clip();
    CHECK_I(rCC.calls, 6); CHECK(EqualRect(&rCC.last, &want));
    /* WM_ACTIVATEAPP 0 releases even if GetForegroundWindow still names the game; AlwaysActive swallows it */
    cfg.always_active = 1;
    CHECK_I(fix_wndproc(g_testWnd, WM_ACTIVATEAPP, 0, 0), 0);
    CHECK_I(rCC.calls, 7); CHECK_I(rCC.nulls, 2);
    /* in the background: moves, sizes and repeated deactivations don't touch another program's clip */
    g_fakeFg = GetDesktopWindow();
    fix_wndproc(g_testWnd, WM_MOVE, 0, 0);
    fix_wndproc(g_testWnd, WM_SIZE, 0, 0);
    fix_wndproc(g_testWnd, WM_ACTIVATEAPP, 0, 0);
    poll_clip();
    CHECK_I(rCC.calls, 7);
    /* AlwaysActive off: same clip handling, the deactivation goes on to the game */
    cfg.always_active = 0;
    g_fakeFg = g_testWnd;
    fix_wndproc(g_testWnd, WM_ACTIVATEAPP, 1, 0);
    CHECK_I(rCC.calls, 8); CHECK_I(g_active, 1);
    g_fakeFg = GetDesktopWindow();
    fix_wndproc(g_testWnd, WM_ACTIVATEAPP, 0, 0);
    CHECK_I(rCC.calls, 9); CHECK_I(rCC.nulls, 3); CHECK_I(g_active, 0);
}
TEST(t_clip_off) {
    clip_setup();
    /* [Display] ClipCursor=0: never called, whatever happens */
    cfg.clip_cursor = 0;
    g_fakeFg = g_testWnd;
    poll_clip(); apply_clip();
    fix_wndproc(g_testWnd, WM_ACTIVATEAPP, 1, 0);
    fix_wndproc(g_testWnd, WM_ACTIVATEAPP, 0, 0);
    CHECK_I(rCC.calls, 0);
    /* no game window yet, or no backbuffer size yet: nothing to clip to */
    cfg.clip_cursor = 1;
    g_hwnd = NULL; poll_clip();
    g_hwnd = g_testWnd; g_bbW = 0; poll_clip();
    CHECK_I(rCC.calls, 0);
    /* minimized while still the foreground window: released (a hidden window created minimized, never shown) */
    g_bbW = 1920; poll_clip();
    CHECK_I(rCC.calls, 1);
    HWND mini = CreateWindowExA(0, "STATIC", "", WS_POPUP | WS_MINIMIZE, 0, 0, 2000, 1000, NULL, NULL, NULL, NULL);
    CHECK(mini && IsIconic(mini));
    g_hwnd = g_fakeFg = mini;
    poll_clip(); apply_clip();
    CHECK_I(rCC.calls, 2); CHECK_I(rCC.nulls, 1);
    if (mini) DestroyWindow(mini);
}

TEST(t_ll_hook_relay) {
    SET_ORIG(o_SetWindowsHookExA, SetWindowsHookExA);
    cfg.relay_ll_hooks = 1;
    HHOOK h = h_SetWindowsHookExA(WH_MOUSE_LL, (HOOKPROC)test_wndproc, GetModuleHandleA(NULL), 0);
    CHECK(h != NULL);
    CHECK(g_llTid != 0 && g_llTid != GetCurrentThreadId());
    if (h) UnhookWindowsHookEx(h);
}

TEST(t_ll_hook_loader_lock) {
    SET_ORIG(o_SetWindowsHookExA, SetWindowsHookExA);
    cfg.relay_ll_hooks = 1;
    CHECK_I(loader_lock_held(), 0);
    RTL_CRITICAL_SECTION *ll = *(RTL_CRITICAL_SECTION **)((BYTE *)__readfsdword(0x30) + PEB_LOADER_LOCK);
    DWORD saved = g_llTid;
    g_llTid = 0;                                   /* no pump thread yet, caller inside a DllMain */
    EnterCriticalSection(ll);
    CHECK_I(loader_lock_held(), 1);
    HHOOK h = h_SetWindowsHookExA(WH_KEYBOARD_LL, (HOOKPROC)test_wndproc, GetModuleHandleA(NULL), 0);
    LeaveCriticalSection(ll);
    CHECK(h != NULL);
    CHECK_I(g_llTid, 0);                           /* installed directly, no thread created */
    if (h) UnhookWindowsHookEx(h);
    g_llTid = saved;
}

/* relay failure paths: recorders instead of real hooks; each test starts with no pump thread (old ones just idle) */
static struct { volatile LONG calls; DWORD tid; int wide; } rHK;
static volatile LONG rCT;
static HHOOK WINAPI rec_HookA(int id, HOOKPROC p, HINSTANCE m, DWORD t) { (void)id; (void)p; (void)m; (void)t; InterlockedIncrement(&rHK.calls); rHK.tid = GetCurrentThreadId(); rHK.wide = 0; return (HHOOK)0x1234; }
static HHOOK WINAPI rec_HookW(int id, HOOKPROC p, HINSTANCE m, DWORD t) { (void)id; (void)p; (void)m; (void)t; InterlockedIncrement(&rHK.calls); rHK.tid = GetCurrentThreadId(); rHK.wide = 1; return (HHOOK)0x5678; }
static HANDLE WINAPI fail_CreateThread(LPSECURITY_ATTRIBUTES a, SIZE_T s, LPTHREAD_START_ROUTINE f, LPVOID p, DWORD fl, LPDWORD id) {
    (void)a; (void)s; (void)f; (void)p; (void)fl; (void)id; InterlockedIncrement(&rCT); return NULL;
}
static HANDLE WINAPI count_CreateThread(LPSECURITY_ATTRIBUTES a, SIZE_T s, LPTHREAD_START_ROUTINE f, LPVOID p, DWORD fl, LPDWORD id) {
    InterlockedIncrement(&rCT); Sleep(20); return CreateThread(a, s, f, p, fl, id);
}
static BOOL WINAPI fail_Post(DWORD t, UINT m, WPARAM w, LPARAM l) { (void)t; (void)m; (void)w; (void)l; return FALSE; }
static BOOL WINAPI drop_Post(DWORD t, UINT m, WPARAM w, LPARAM l) { (void)t; (void)m; (void)w; (void)l; return TRUE; }  /* never arrives */
static void ll_reset(void) {
    cfg.relay_ll_hooks = 1;
    g_llTid = 0; g_llFailed = 0; g_llTimeoutMs = 5000; rCT = 0; memset((void *)&rHK, 0, sizeof rHK);
    SET_ORIG(o_SetWindowsHookExA, rec_HookA); SET_ORIG(o_SetWindowsHookExW, rec_HookW);
    SET_ORIG(g_llCreateThread, CreateThread); SET_ORIG(g_llPost, PostThreadMessageA);
}
TEST(t_ll_hook_wide) {
    ll_reset();
    CHECK(h_SetWindowsHookExW(WH_KEYBOARD_LL, (HOOKPROC)test_wndproc, NULL, 0) == (HHOOK)0x5678);
    CHECK_I(rHK.wide, 1);
    CHECK(g_llTid != 0); CHECK_I(rHK.tid, g_llTid);          /* installed on the pump thread */
    CHECK(h_SetWindowsHookExW(WH_CBT, (HOOKPROC)test_wndproc, NULL, GetCurrentThreadId()) == (HHOOK)0x5678);
    CHECK_I(rHK.tid, GetCurrentThreadId());                  /* other hook types untouched */
}
TEST(t_ll_hook_no_thread) {
    ll_reset();
    SET_ORIG(g_llCreateThread, fail_CreateThread);
    CHECK(h_SetWindowsHookExA(WH_MOUSE_LL, (HOOKPROC)test_wndproc, NULL, 0) == (HHOOK)0x1234);
    CHECK_I(rHK.tid, GetCurrentThreadId());                  /* installed directly */
    CHECK_I(g_llFailed, 1); CHECK_I(g_llTid, 0);
    h_SetWindowsHookExA(WH_KEYBOARD_LL, (HOOKPROC)test_wndproc, NULL, 0);
    CHECK_I(rCT, 1);                                         /* not retried */
    CHECK_I(rHK.calls, 2);
}
TEST(t_ll_hook_post_fails) {
    ll_reset();
    SET_ORIG(g_llPost, fail_Post);
    CHECK(h_SetWindowsHookExA(WH_MOUSE_LL, (HOOKPROC)test_wndproc, NULL, 0) == (HHOOK)0x1234);
    CHECK(g_llTid != 0);
    CHECK_I(rHK.tid, GetCurrentThreadId()); CHECK_I(rHK.calls, 1);
}
TEST(t_ll_hook_not_taken) {
    ll_reset();
    g_llTimeoutMs = 50;
    SET_ORIG(g_llPost, drop_Post);
    DWORD t0 = GetTickCount();
    CHECK(h_SetWindowsHookExA(WH_MOUSE_LL, (HOOKPROC)test_wndproc, NULL, 0) == (HHOOK)0x1234);
    CHECK(GetTickCount() - t0 < 2000);
    CHECK_I(rHK.tid, GetCurrentThreadId()); CHECK_I(rHK.calls, 1);
}
static DWORD WINAPI ll_racer(LPVOID go) {
    WaitForSingleObject((HANDLE)go, INFINITE);
    return h_SetWindowsHookExA(WH_KEYBOARD_LL, (HOOKPROC)test_wndproc, NULL, 0) == (HHOOK)0x1234;
}
TEST(t_ll_hook_race) {
    ll_reset();
    SET_ORIG(g_llCreateThread, count_CreateThread);
    HANDLE go = CreateEventA(NULL, TRUE, FALSE, NULL), th[4];
    for (int i = 0; i < 4; i++) th[i] = CreateThread(NULL, 0, ll_racer, go, 0, NULL);
    SetEvent(go);
    WaitForMultipleObjects(4, th, TRUE, 10000);
    for (int i = 0; i < 4; i++) { DWORD ok = 0; GetExitCodeThread(th[i], &ok); CHECK_I(ok, 1); CloseHandle(th[i]); }
    CloseHandle(go);
    CHECK_I(rCT, 1);                                         /* one pump thread */
    CHECK_I(rHK.calls, 4); CHECK_I(rHK.tid, g_llTid);        /* all four relayed */
}

static struct { int calls; int w, h; } rGI;
static void *__fastcall rec_GameInit(void *self, void *edx, int w, int h, HWND hwnd) { (void)edx; (void)hwnd; rGI.calls++; rGI.w = w; rGI.h = h; return self; }
static struct { int calls; char path[MAX_PATH]; } rCI;
static BOOL __fastcall rec_CreateIniData(void *self, void *edx, const char *p) { (void)self; (void)edx; rCI.calls++; lstrcpynA(rCI.path, p, MAX_PATH); return TRUE; }
static float g_ecaSet[4];
static int g_ecaChange;
static void __fastcall rec_EventCamArea(void *self, void *edx) { (void)edx; if (g_ecaChange) memcpy((BYTE *)self + 0x114, g_ecaSet, sizeof g_ecaSet); }
TEST(t_game_size) {
    SET_ORIG(o_GameInit, rec_GameInit);
    SET_ORIG(o_CreateIniData, rec_CreateIniData);
    SET_ORIG(o_EventCamArea, rec_EventCamArea);
    h_GameInit((void *)0x10, NULL, 1024, 768, NULL);
    CHECK_I(rGI.w, 1024);                        /* no game size: unchanged */
    g_gameW = 1920; g_gameH = 1080;
    h_GameInit((void *)0x10, NULL, 1024, 768, NULL);
    CHECK_I(rGI.w, 1920); CHECK_I(rGI.h, 1080);
    CHECK(g_game == (void *)0x10);
    /* missing menu_1920_1080.ini (the tests run in an empty folder): falls back to 1024x768 and is remembered */
    h_CreateIniData(NULL, NULL, "data/menu/menu_1920_1080.ini");
    CHECK(!lstrcmpA(rCI.path, "data/menu/menu_1024_768.ini"));
    CHECK(!lstrcmpA(g_menuPath, "data/menu/menu_1024_768.ini"));
    g_menuPath[0] = 0;
    h_CreateIniData(NULL, NULL, "data/cfg/other.ini");
    CHECK(!lstrcmpA(rCI.path, "data/cfg/other.ini")); CHECK_I(g_menuPath[0], 0);
    /* event camera */
    BYTE obj[0x200] = {0};
    float *f = (float *)(obj + 0x114);
    g_ecaChange = 1; g_ecaSet[0] = 0.1f; g_ecaSet[1] = 0.2f; g_ecaSet[2] = 0.3f; g_ecaSet[3] = 0.4f;
    h_EventCamArea(obj, NULL);
    CHECK_F(f[0], 0.1f * 1.875f); CHECK_F(f[1], 0.2f * 1.40625f); CHECK_F(f[2], 0.3f * 1.875f); CHECK_F(f[3], 0.4f * 1.40625f);
    g_ecaChange = 0;
    h_EventCamArea(obj, NULL);                   /* item not found: unchanged */
    CHECK_F(f[0], 0.1f * 1.875f);
}

static const char *MENU_INI =
    "[G1 I1]\r\nName=Page message\r\nItemID=0x10000000\r\nPos=0,0,1024,768\r\n"
    "[G1 I2]\r\nName=bg\r\nItemID=0x10000002\r\nParentID=0x10000000\r\nPos=-20,142,296,142\r\n"
    "[G2]\r\nName=Group shortcuts\r\nItemID=0x3F020000\r\nHorizSlide=-54\r\n"
    "[G3]\r\nName=Right panel\r\nItemID=0x3F030000\r\nHorizSlide=30\r\n"
    "[G4]\r\nName=FBAC levels slideout\r\nItemID=0x3F420000\r\nHorizSlide=-512\r\n"
    "[G5]\r\nName=Slide Chronometer\r\nItemID=0x3FF00000\r\nParentID=0x3F000000\r\nPos=1893,501,284,384\r\n"
    "[G6]\r\nName=Clock Face\r\nItemID=0x3FE00000\r\nParentID=0x3F000000\r\nPos=-300,1160,323,275\r\n"
    "[G7]\r\nName=Group messages\r\nItemID=0x3F040000\r\nParentID=0x3F000000\r\nPos=394,130,811,130\r\n"
    "[G8]\r\nName=Charts\r\nItemID=0x3F002000\r\nParentID=0x3F040000\r\nPos=1466,140,61,141\r\n"
    "[G9]\r\nName=Group automatic target spotting\r\nItemID=0x3F330000\r\nParentID=0x3F000000\r\nPos=0,1080,1920,1080\r\n"
    "[G10]\r\nName=Message box\r\nItemID=0x3F340000\r\nParentID=0x3F330000\r\nPos=455,-234,450,300\r\n";
static BYTE g_items[6][0x100];
static unsigned g_findCalls;
static void *__fastcall fake_FindItem(void *self, void *edx, unsigned id, void *b, int quiet) {
    (void)self; (void)edx; (void)b; (void)quiet; g_findCalls++;
    return id == 0x3F020000 ? g_items[0] : id == 0x3F420000 ? g_items[1] : id == 0x3FF00000 ? g_items[2] : id == 0x3FE00000 ? g_items[3] : id == 0x3F002000 ? g_items[4] : id == 0x3F340000 ? g_items[5] : NULL;
}
static void *fakeGameVt[0x20];
static void *fakeGame[2] = {fakeGameVt, 0};
TEST(t_menu_files) {
    FILE *f = fopen("menu_test.ini", "wb"); fputs(MENU_INI, f); fclose(f);
    float r[4];
    lstrcpyA(g_menuPath, "menu_test.ini");
    msg_background(r);
    CHECK_F(r[0], -20); CHECK_F(r[1], 142); CHECK_F(r[2], 296); CHECK_F(r[3], 142);
    lstrcpyA(g_menuPath, "missing.ini");
    msg_background(r);
    CHECK_F(r[0], -20); CHECK_F(r[1], 132);      /* GWX-KC defaults */
    /* slide-outs: groups with a negative HorizSlide move left by the side width */
    lstrcpyA(g_menuPath, "menu_test.ini");
    ws_setup(); cfg.slideouts_to_edge = 1; cfg.parked_to_edge = 1;    fakeGameVt[0x54 / 4] = (void *)fake_FindItem; g_game = fakeGame;
    *(float *)(g_items[0] + 0x78) = 0; *(float *)(g_items[1] + 0x78) = 10; *(float *)(g_items[2] + 0x78) = 1893; *(float *)(g_items[3] + 0x78) = -300; *(float *)(g_items[4] + 0x78) = 1466;
    slideouts_to_edge();
    CHECK_I(g_findCalls, 0);                    /* only with sh3.exe at 0x00400000 */
    g_exeLo = 0x400000;
    slideouts_to_edge();
    float extra = (3440.0f / 1440.0f * 1080.0f - 1920.0f) * 0.5f;
    CHECK_F(*(float *)(g_items[0] + 0x78), -extra);
    CHECK_F(*(float *)(g_items[1] + 0x78), 10 - extra);
    CHECK_F(*(float *)(g_items[2] + 0x78), 1893 + extra);   /* the stopwatch parked past the right edge moves right */
    CHECK_F(*(float *)(g_items[3] + 0x78), -300 - extra);   /* the clock parked past the left edge moves left */
    CHECK_F(*(float *)(g_items[4] + 0x78), 1466 + extra);   /* GWX chart tabs: 1466 in a parent at 394 = 1860, at the right edge */
    slideouts_to_edge();                         /* once per item */
    CHECK_F(*(float *)(g_items[0] + 0x78), -extra);
    CHECK_F(*(float *)(g_items[2] + 0x78), 1893 + extra);
    CHECK_F(*(float *)(g_items[3] + 0x78), -300 - extra);
    CHECK_F(*(float *)(g_items[4] + 0x78), 1466 + extra);
    /* the order box ("Merchant spotted!") goes to the middle of 1920x1080, once; not without a game size (stock) */
    int keepW = g_gameW, keepH = g_gameH;
    float *bx = (float *)(g_items[5] + 0x78), *by = (float *)(g_items[5] + 0x7c);
    *bx = 455; *by = -234;
    g_gameW = g_gameH = 0;
    orderbox_centre();
    CHECK_F(*bx, 455);
    g_gameW = 1920; g_gameH = 1080;
    orderbox_centre();
    CHECK_F(*bx, 735); CHECK_F(*by, -390);
    orderbox_centre();
    CHECK_F(*bx, 735); CHECK_F(*by, -390);
    g_gameW = keepW; g_gameH = keepH;
    remove("menu_test.ini");
}

static int g_camSetRTCalls;
static void __fastcall rec_CamSetRT(void *self, void *edx, void *tex, int a, int b, float x0, float y0, float x1, float y1, float pa) {
    (void)self; (void)edx; (void)tex; (void)a; (void)b; (void)x0; (void)y0; (void)x1; (void)y1; (void)pa; g_camSetRTCalls++;
}
static float g_reflSeen, g_reflMin, g_reflInv;
static BYTE __fastcall rec_ReflRender(void *self, void *edx, void *cam, void *t, int b) {
    (void)edx; (void)t;
    if (self) { g_reflMin = cam_f(self, 0x54); g_reflInv = cam_f(self, 0x5c); }
    g_reflSeen = cam_f(cam, 0xf0); return (BYTE)b;
}
TEST(t_scene_effects) {
    ws_setup(); cfg.widen_scene_effects = 1;
    void *cam = cam_new();
    BYTE *rt = tex_new(1024, 1024, "GameRenderTarget", 1), *other = tex_new(256, 256, "Reflection", 1);
    SET_ORIG(o_CamSetRT, rec_CamSetRT);
    SET_ORIG(o_CamReleaseRT, rec_QueryStop);
    wide_cam_set(cam, WS_K);
    h_CamSetRT(cam, NULL, other, 0, 0, 0, 0, 1, 1, 1);
    CHECK(g_rtCam == NULL);
    h_CamSetRT(cam, NULL, rt, 0, 0, 0, 0, 1, 1, 1);
    CHECK(g_rtCam == cam); CHECK_F(g_rtK, WS_K);
    h_CamReleaseRT(cam, NULL);
    CHECK(g_rtCam == NULL);
    wide_cam_set(cam, 1.0f);
    h_CamSetRT(cam, NULL, rt, 0, 0, 0, 0, 1, 1, 1);
    CHECK(g_rtCam == NULL);
    CHECK_I(g_camSetRTCalls, 3);
    /* the water's reflection: the mirror camera takes the factor of the widened camera it was copied from */
    BYTE *water = tex_new(256, 256, "WaterEnvironment", 1);
    void *mirror = cam_new();
    cam_setf(cam, 0xe4, 0.7f); cam_setf(cam, 0x90, 12.0f); cam_setf(cam, 0x94, 3.0f); cam_setf(cam, 0x98, -7.0f);
    cam_setf(mirror, 0xe4, 0.7f); cam_setf(mirror, 0x90, 12.0f); cam_setf(mirror, 0x94, -3.0f); cam_setf(mirror, 0x98, -7.0f);
    h_CamSetRT(mirror, NULL, water, 0, 0, 0, 0, 1, 1, 1);      /* the view isn't widened */
    CHECK(g_rtCam == NULL);
    wide_cam_set(cam, WS_K); wide_cam_set(mirror, WS_K);       /* the mirror camera's own entry (left by its last release) doesn't count */
    h_CamSetRT(mirror, NULL, water, 0, 0, 0, 0, 1, 1, 1);
    CHECK(g_rtCam == mirror); CHECK_F(g_rtK, WS_K);
    kernel_wh(256, 256);                                       /* Kernel's SetParameters call for the texture */
    SET_ORIG(o_SetParameters, rec_SetParameters);
    h_SetParameters(mirror, NULL, 0, 0, 1, 1, 1000, 0.01f, 0.7f, 16.0f / 9.0f, 0, 0);
    CHECK_F(rSP.a[6], 0.7f * WS_K); CHECK_F(rSP.a[7], 16.0f / 9.0f * WS_K); CHECK_F(cam_f(mirror, 0xe4), 0.7f);
    /* the size test for hiding reflections sees the 16:9 scale, only on the mirror camera and only during the call */
    SET_ORIG(o_ReflRender, rec_ReflRender);
    cam_setf(mirror, 0xf0, 1.0f / (0.7f * WS_K)); cam_setf(cam, 0xf0, 2.0f);
    CHECK_I(h_ReflRender(NULL, NULL, mirror, NULL, 1), 1);
    CHECK_F(g_reflSeen, 1.0f / 0.7f); CHECK_F(cam_f(mirror, 0xf0), 1.0f / (0.7f * WS_K));
    CHECK_I(h_ReflRender(NULL, NULL, cam, NULL, 0), 0); CHECK_F(g_reflSeen, 2.0f);
    /* ShipReflections: a hull fading in up to 2.0 gets the range 0.02..0.2 for the call; a range that is fine stays */
    void *refl = cam_new();
    cam_setf(refl, 0x54, 0.05f); cam_setf(refl, 0x58, 2.0f); cam_setf(refl, 0x5c, 1.0f / 1.95f);
    h_ReflRender(refl, NULL, cam, NULL, 1); CHECK_F(g_reflMin, 0.05f); CHECK_F(g_reflInv, 1.0f / 1.95f);   /* off */
    cfg.ship_reflections = 1;
    h_ReflRender(refl, NULL, cam, NULL, 1); CHECK_F(g_reflMin, 0.02f); CHECK_F(g_reflInv, 1.0f / 0.18f);
    CHECK_F(cam_f(refl, 0x54), 0.05f); CHECK_F(cam_f(refl, 0x5c), 1.0f / 1.95f);
    cam_setf(refl, 0x58, 0.2f);
    h_ReflRender(refl, NULL, cam, NULL, 1); CHECK_F(g_reflMin, 0.05f);
    free(refl);
    h_CamReleaseRT(mirror, NULL);
    CHECK(g_rtCam == NULL);
    cam_setf(mirror, 0x98, -8.0f);                            /* another view's reflection */
    h_CamSetRT(mirror, NULL, water, 0, 0, 0, 0, 1, 1, 1);
    CHECK(g_rtCam == NULL);
    free(mirror); free(water);
    free(cam); free(rt); free(other);
}

/* ---------- helpers ---------- */
static BYTE g_codeBuf[64] = {0x83, 0xec, 0x0c, 0x56, 0x90, 0x90, 0xc2, 0x0c, 0x00};
static void __fastcall dummy_detour(void *self, void *edx) { (void)self; (void)edx; }
static void *g_dummyOrig;
TEST(t_helpers) {
    int stackVar = 0;
    CHECK(readable(&stackVar, sizeof stackVar));
    CHECK(readable(g_codeBuf, sizeof g_codeBuf));
    CHECK(!readable(NULL, 4));
    CHECK(!readable((void *)0x10, 4));
    /* hook_checked refuses on a prologue or ret mismatch before touching MinHook */
    CHECK(!hook_checked("t1", g_codeBuf, "\x83\xec\x0d", 3, 0, NULL, 0, (void *)dummy_detour, &g_dummyOrig));
    CHECK(!hook_checked("t2", g_codeBuf, "\x83\xec\x0c", 3, 6, "\xc2\x08\x00", 3, (void *)dummy_detour, &g_dummyOrig));
    CHECK(!hook_checked("t3", (void *)SH3_GAME_INIT, "\x53", 1, 0, NULL, 0, (void *)dummy_detour, &g_dummyOrig));
    CHECK(g_dummyOrig == NULL);
    /* seen_first */
    int tbl[3], n = 0, k;
    k = 5; CHECK(seen_first(tbl, &n, 3, &k, sizeof k));
    CHECK(!seen_first(tbl, &n, 3, &k, sizeof k));
    k = 6; CHECK(seen_first(tbl, &n, 3, &k, sizeof k));
    k = 7; CHECK(seen_first(tbl, &n, 3, &k, sizeof k));
    k = 8; CHECK(!seen_first(tbl, &n, 3, &k, sizeof k));   /* full */
    CHECK_I(n, 3);
    /* message box centring needs sh3.exe: nothing happens here (and nothing crashes) */
    g_gameW = 1920; g_gameH = 1080;
    msgpage_centre();
    CHECK(!strcmp(menu_path(), "data/menu/menu_1024_768.ini"));
}

/* ---------- config ---------- */
static char g_iniPath[MAX_PATH];
static void write_ini(const char *text) { FILE *f = fopen(g_iniPath, "wb"); fputs(text, f); fclose(f); }
TEST(t_monitor_matches) {
    CHECK(monitor_matches("1", "\\\\.\\DISPLAY1"));
    CHECK(monitor_matches("3", "\\\\.\\DISPLAY3"));
    CHECK(monitor_matches(" 3 ", "\\\\.\\DISPLAY3"));
    CHECK(!monitor_matches("1", "\\\\.\\DISPLAY10"));
    CHECK(!monitor_matches("10", "\\\\.\\DISPLAY1"));
    CHECK(!monitor_matches("0", "\\\\.\\DISPLAY0"));
    CHECK(!monitor_matches("-1", "\\\\.\\DISPLAY1"));
    CHECK(monitor_matches("display2", "\\\\.\\DISPLAY2"));
    CHECK(monitor_matches("\\\\.\\DISPLAY2", "\\\\.\\DISPLAY2"));
    CHECK(!monitor_matches("DISPLAY2", "\\\\.\\DISPLAY20"));
    CHECK(!monitor_matches("", "\\\\.\\DISPLAY1"));
    CHECK(!monitor_matches(NULL, "\\\\.\\DISPLAY1"));
}
TEST(t_pick_monitor) {
    /* on the machine running the tests: "0" and an unknown name give the primary monitor; the primary by name too */
    RECT p, r; char dev[CCHDEVICENAME], d2[CCHDEVICENAME];
    POINT origin = {0, 0};
    MONITORINFO mi = {sizeof mi};
    GetMonitorInfoA(MonitorFromPoint(origin, MONITOR_DEFAULTTOPRIMARY), &mi);
    CHECK_I(pick_monitor("0", &p, dev, sizeof dev), 1);
    CHECK(EqualRect(&p, &mi.rcMonitor));
    CHECK(!strncmp(dev, "\\\\.\\DISPLAY", 11));
    CHECK_I(pick_monitor("", &r, d2, sizeof d2), 1);
    CHECK(EqualRect(&r, &p));
    CHECK_I(pick_monitor("NOSUCHMONITOR", &r, d2, sizeof d2), 0);
    CHECK(EqualRect(&r, &p)); CHECK(!strcmp(d2, dev));
    CHECK_I(pick_monitor(dev, &r, d2, sizeof d2), 1);
    CHECK(EqualRect(&r, &p)); CHECK(!strcmp(d2, dev));
}
TEST(t_config_defaults) {
    remove(g_iniPath);
    load_config(GetModuleHandleA(NULL));
    CHECK_I(cfg.skip_intro, 0);
    CHECK_I(cfg.enabled, 1); CHECK_I(cfg.block_mode_changes, 1); CHECK_I(cfg.borderless, 1); CHECK_I(cfg.pillarbox, 1);
    CHECK_I(cfg.clip_cursor, 1); CHECK_I(cfg.dpi_aware, 1); CHECK_I(cfg.relay_ll_hooks, 1);
    CHECK_I(cfg.always_active, 1); CHECK_I(cfg.background_audio, 1); CHECK_I(cfg.no_power_throttling, 1);
    CHECK_I(cfg.widescreen, 0); CHECK_I(cfg.correct_aspect, 1); CHECK_I(cfg.widen_scene_effects, 1);
    CHECK_I(cfg.fix_sun_probe, 1); CHECK_I(cfg.fix_sun_halo, 1); CHECK_I(cfg.sun_count_scale, 1);
    CHECK_I(cfg.scale_particles, 1); CHECK_I(cfg.ship_reflections, 0);
    CHECK_I(cfg.out_w, 0); CHECK_I(cfg.out_h, 0); CHECK_I(cfg.supersample, 1);
    CHECK_I(cfg.anisotropic_filtering, 0);
    CHECK_I(cfg.clip_interface, 0); CHECK_I(cfg.widen_overlays, 1); CHECK_I(cfg.slideouts_to_edge, 1); CHECK_I(cfg.parked_to_edge, 1); CHECK_I(cfg.hide_damage_sprites, 1);
    CHECK_I(cfg.disp_w, 1920); CHECK_I(cfg.disp_h, 1080);
    CHECK_I(cfg.game_w, 0); CHECK_I(cfg.game_h, 0); CHECK_I(cfg.fix_event_camera, 1); CHECK_I(cfg.fix_dialog_cursor, 1); CHECK_I(cfg.no_dialog_warp, 0);
    CHECK_I(cfg.ls_enabled, 1); CHECK_I(cfg.ls_maxscale, 1);
    CHECK_I(cfg.ld_max_fps, 10); CHECK_I(cfg.ld_no_tex_compression, 0); CHECK_I(cfg.ld_fast_binding, 1);
    CHECK_I(cfg.ld_fast_dxt, 1);
    CHECK_I(cfg.d3d9ex, 0); CHECK_I(cfg.flip_model, 0); CHECK_I(cfg.frame_latency, 0);
    CHECK_I(cfg.debug_log, 0);
    CHECK_F(cfg.sun_halo_strength, 1.0f);
    CHECK_I(cfg.pp_aa, 0); CHECK_F(cfg.pp_sharpen, 0); CHECK_F(cfg.pp_ao, 0); CHECK_F(cfg.pp_ao_radius, 1.5f); CHECK_F(cfg.pp_soft, 0);
    CHECK(!strcmp(cfg.monitor, "0"));
    CHECK_F(cfg.ls_tx, 0.044f); CHECK_F(cfg.ls_ty, 0.0205f); CHECK_F(cfg.ls_sx, 0.04f); CHECK_F(cfg.ls_sy, 0.02f);
}
TEST(t_config_values) {
    write_ini("[Startup]\r\nSkipIntro=1\r\n"
              "[Display]\r\nEnabled=1\r\nBorderless=0\r\nOutputWidth=-1\r\nOutputHeight=-1\r\nSupersample=3\r\nAnisotropicFiltering=99\r\n"
              "GameWidth=-1\r\nGameHeight=768\r\nFixEventCamera=0\r\nFixDialogCursor=0\r\nNoDialogCursorWarp=1\r\nFixSunGlareProbe=0\r\n[Widescreen]\r\nEnabled=1\r\nCorrectAspect=0\r\nClipInterface=1\r\n"
              "[System]\r\nAlwaysActive=0\r\n[Loading]\r\nLoadScreenMaxFps=0\r\nNoTextureCompression=1\r\n[Resolution]\r\nDisplayWidth=2560\r\nDisplayHeight=1440\r\n"
              "[LoadScreens]\r\nEnabled=0\r\ntx=0.5\r\nmaxscale=false\r\n[Debug]\r\nLog=1\r\n");
    load_config(GetModuleHandleA(NULL));
    CHECK_I(cfg.skip_intro, 1);
    CHECK_I(cfg.borderless, 0); CHECK_I(cfg.out_w, -1); CHECK_I(cfg.supersample, 1);   /* 3 is not a power of two */
    CHECK_I(cfg.anisotropic_filtering, 16);
    CHECK_I(cfg.fix_sun_probe, 0); CHECK_I(cfg.widescreen, 1); CHECK_I(cfg.correct_aspect, 0); CHECK_I(cfg.clip_interface, 1);
    CHECK_I(cfg.game_w, -1); CHECK_I(cfg.game_h, 768); CHECK_I(cfg.fix_event_camera, 0); CHECK_I(cfg.fix_dialog_cursor, 0); CHECK_I(cfg.no_dialog_warp, 1);
    CHECK_I(cfg.ld_max_fps, 0); CHECK_I(cfg.ld_no_tex_compression, 1);
    CHECK_I(cfg.always_active, 0); CHECK_I(cfg.disp_w, 2560); CHECK_I(cfg.disp_h, 1440);
    CHECK_I(cfg.ls_enabled, 0); CHECK_F(cfg.ls_tx, 0.5f); CHECK_F(cfg.ls_ty, 0.0205f); CHECK_I(cfg.ls_maxscale, 0);
    CHECK_I(cfg.debug_log, 1);
    CHECK_F(cfg.sun_halo_strength, 1.0f);
    write_ini("[Display]\r\nSunHaloStrength=2.5\r\n");
    load_config(GetModuleHandleA(NULL));
    CHECK_F(cfg.sun_halo_strength, 2.5f);
    write_ini("[Display]\r\nSunHaloStrength=-1\r\n");
    load_config(GetModuleHandleA(NULL));
    CHECK_F(cfg.sun_halo_strength, 1.0f);
    write_ini("[Display]\r\nSunHaloStrength=50\r\n");
    load_config(GetModuleHandleA(NULL));
    CHECK_F(cfg.sun_halo_strength, 10.0f);
    write_ini("[PostProcess]\r\nAntialiasing=1\r\nSharpen=0.3\r\nAmbientOcclusion=9\r\nAmbientOcclusionRadius=0\r\nSoftParticles=-1\r\n");
    load_config(GetModuleHandleA(NULL));
    CHECK_I(cfg.pp_aa, 1); CHECK_F(cfg.pp_sharpen, 0.3f); CHECK_F(cfg.pp_ao, 2.0f); CHECK_F(cfg.pp_ao_radius, 0.1f); CHECK_F(cfg.pp_soft, 0);
    write_ini("[Loading]\r\nFastTextureCompression=0\r\n");
    load_config(GetModuleHandleA(NULL));
    CHECK_I(cfg.ld_fast_dxt, 0);
    write_ini("[System]\r\nD3D9Ex=1\r\n");
    g_altD3d9 = 0;
    load_config(GetModuleHandleA(NULL));
    CHECK_I(cfg.d3d9ex, 1);
    write_ini("[System]\r\nD3D9Ex=1\r\nFlipModel=1\r\nMaxFrameLatency=1\r\n");
    load_config(GetModuleHandleA(NULL));
    CHECK_I(cfg.flip_model, 1); CHECK_I(cfg.frame_latency, 1);
    write_ini("[System]\r\nFlipModel=5\r\nMaxFrameLatency=99\r\n");
    load_config(GetModuleHandleA(NULL));
    CHECK_I(cfg.flip_model, 1); CHECK_I(cfg.frame_latency, 0);
    {   /* D3D9Dll naming System32's own d3d9.dll: not another runtime, D3D9Ex stays */
        char ini[MAX_PATH * 2];
        wsprintfA(ini, "[System]\r\nD3D9Ex=1\r\nD3D9Dll=%s\r\n", system_d3d9_path());
        write_ini(ini);
        load_config(GetModuleHandleA(NULL));
        CHECK_I(g_altD3d9, 0); CHECK_I(cfg.d3d9ex, 1); CHECK_I(g_exRefused, 0);
        CHECK(!lstrcmpiA(real_d3d9_path(), system_d3d9_path()));
    }
    {   /* D3D9Dll (another existing file, here this test exe): used, D3D9Ex refused */
        char ini[MAX_PATH * 2], me[MAX_PATH];
        GetModuleFileNameA(NULL, me, MAX_PATH);
        wsprintfA(ini, "[System]\r\nD3D9Ex=1\r\nD3D9Dll=%s\r\n", me);
        write_ini(ini);
        load_config(GetModuleHandleA(NULL));
        CHECK_I(g_altD3d9, 1); CHECK_I(cfg.d3d9ex, 0); CHECK_I(g_exRefused, 1);
        CHECK(!lstrcmpiA(real_d3d9_path(), me));
        write_ini("[System]\r\nD3D9Dll=no\\such.dll\r\n");   /* missing: System32's */
        load_config(GetModuleHandleA(NULL));
        CHECK_I(g_altD3d9, 0); CHECK(!lstrcmpiA(real_d3d9_path(), system_d3d9_path()));
        g_exRefused = 0;
    }
    write_ini("[Display]\r\nMonitor=3\r\n");
    load_config(GetModuleHandleA(NULL));
    CHECK(!strcmp(cfg.monitor, "3"));
    write_ini("[Display]\r\nSupersample=4\r\n[LoadScreens]\r\nmaxscale=yes\r\n");
    load_config(GetModuleHandleA(NULL));
    CHECK_I(cfg.supersample, 4); CHECK_I(cfg.ls_maxscale, 1);
    remove(g_iniPath);
}

static IDirect3D9 *Direct3DCreate9_sys(void) {
    HMODULE m = LoadLibraryA(system_d3d9_path());
    IDirect3D9 *(WINAPI *c)(UINT) = m ? (IDirect3D9 *(WINAPI *)(UINT))GetProcAddress(m, "Direct3DCreate9") : NULL;
    return c ? c(D3D_SDK_VERSION) : NULL;
}
#include "post_test.h"

/* ---------- [System] FlipModel / MaxFrameLatency (device.c), on a real Windows 9Ex device ---------- */
TEST(t_flip_model) {
    HWND oldHwnd = g_hwnd; int oldEx = g_exDevice;
    cfg.flip_model = 0; g_exDevice = 1; g_hwnd = g_testWnd; g_flipOff = 0;
    CHECK_I(flip_wanted(NULL), 0);
    cfg.flip_model = 1;
    CHECK_I(flip_wanted(NULL), 1); CHECK_I(flip_wanted(g_testWnd), 1);
    CHECK_I(flip_wanted((HWND)(UINT_PTR)0x1234), 0);                     /* another window */
    g_exDevice = 0; CHECK_I(flip_wanted(NULL), 0); g_exDevice = 1;        /* plain device */
    g_flipOff = 1; CHECK_I(flip_wanted(NULL), 0); g_flipOff = 0;          /* given up */
    HMODULE m = LoadLibraryA("d3d9.dll");
    HRESULT (WINAPI *create)(UINT, IDirect3D9Ex **) = m ? (HRESULT (WINAPI *)(UINT, IDirect3D9Ex **))GetProcAddress(m, "Direct3DCreate9Ex") : NULL;
    IDirect3D9Ex *d3d = NULL; IDirect3DDevice9Ex *dx = NULL;
    if (create) create(D3D_SDK_VERSION, &d3d);
    CHECK(d3d != NULL);
    if (d3d) {
        D3DPRESENT_PARAMETERS pp = {0};   /* like the game's: COPY, lockable, bigger than the window */
        pp.Windowed = TRUE; pp.SwapEffect = D3DSWAPEFFECT_COPY; pp.BackBufferWidth = 4000; pp.BackBufferHeight = 2000;
        pp.BackBufferFormat = D3DFMT_A8R8G8B8; pp.hDeviceWindow = g_testWnd; pp.Flags = D3DPRESENTFLAG_LOCKABLE_BACKBUFFER;
        pp.PresentationInterval = D3DPRESENT_INTERVAL_IMMEDIATE;
        HRESULT hr = IDirect3D9Ex_CreateDeviceEx(d3d, D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, g_testWnd, D3DCREATE_HARDWARE_VERTEXPROCESSING, &pp, NULL, &dx);
        CHECK(SUCCEEDED(hr) && dx);
    }
    if (dx) {
        IDirect3DDevice9 *dev = (IDirect3DDevice9 *)dx;
        HRESULT hr = E_FAIL;
        RECT src = {0, 0, 2000, 1000}, dst = {100, 0, 1900, 1000};
        CHECK_I(flip_present(dev, &src, &dst, &hr), 1);                    /* pillarboxed, scaled */
        CHECK(SUCCEEDED(hr)); CHECK(g_flip != NULL); CHECK_I(g_flipW, 2000); CHECK_I(g_flipH, 1000); CHECK_I(g_flipShown, 1);
        IDirect3DSwapChain9 *first = g_flip;
        CHECK_I(flip_present(dev, &src, NULL, &hr), 1); CHECK(SUCCEEDED(hr)); /* 1:1, whole window */
        CHECK(g_flip == first);                                              /* kept */
        CHECK_I(flip_present(dev, NULL, NULL, &hr), 1); CHECK(SUCCEEDED(hr)); /* whole backbuffer, scaled down */
        SetWindowPos(g_testWnd, NULL, 0, 0, 1000, 500, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
        CHECK_I(flip_present(dev, &src, NULL, &hr), 1); CHECK(SUCCEEDED(hr));
        CHECK_I(g_flipW, 1000); CHECK_I(g_flipH, 500);                       /* new chain for the new client size */
        SetWindowPos(g_testWnd, NULL, 0, 0, 2000, 1000, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
        flip_release();
        CHECK(g_flip == NULL); CHECK_I(g_flipW, 0);
        CHECK_I(flip_present(dev, &src, NULL, &hr), 1); CHECK(SUCCEEDED(hr)); CHECK(g_flip != NULL);   /* recreated */
        flip_release();
        cfg.frame_latency = 1;
        apply_frame_latency(dev);
        UINT lat = 0; IDirect3DDevice9Ex_GetMaximumFrameLatency(dx, &lat);
        CHECK_I(lat, 1);
        cfg.frame_latency = 0;
        IDirect3DDevice9Ex_Release(dx);
    }
    if (d3d) IDirect3D9Ex_Release(d3d);
    cfg.flip_model = 0; g_flipShown = 0; g_flipMade = 0; g_flipOff = 0;
    g_hwnd = oldHwnd; g_exDevice = oldEx;
}

/* ---------- [System] D3D9Ex (ex.c) ---------- */
static struct { int calls; DWORD usage; D3DPOOL pool; int failDynamic; } rEX;
static HRESULT WINAPI rec_ExTex(IDirect3DDevice9 *d, UINT w, UINT h, UINT lv, DWORD u, D3DFORMAT f, D3DPOOL p, IDirect3DTexture9 **o, HANDLE *sh) {
    (void)d; (void)w; (void)h; (void)lv; (void)f; (void)o; (void)sh;
    rEX.calls++; rEX.usage = u; rEX.pool = p;
    return rEX.failDynamic && (u & D3DUSAGE_DYNAMIC) ? D3DERR_INVALIDCALL : D3D_OK;
}
static HRESULT WINAPI rec_ExCube(IDirect3DDevice9 *d, UINT e, UINT lv, DWORD u, D3DFORMAT f, D3DPOOL p, IDirect3DCubeTexture9 **o, HANDLE *sh) {
    (void)d; (void)e; (void)lv; (void)f; (void)o; (void)sh; rEX.calls++; rEX.usage = u; rEX.pool = p; return D3D_OK;
}
static HRESULT WINAPI rec_ExVol(IDirect3DDevice9 *d, UINT w, UINT h, UINT z, UINT lv, DWORD u, D3DFORMAT f, D3DPOOL p, IDirect3DVolumeTexture9 **o, HANDLE *sh) {
    (void)d; (void)w; (void)h; (void)z; (void)lv; (void)f; (void)o; (void)sh; rEX.calls++; rEX.usage = u; rEX.pool = p; return D3D_OK;
}
static HRESULT WINAPI rec_ExVB(IDirect3DDevice9 *d, UINT len, DWORD u, DWORD fvf, D3DPOOL p, IDirect3DVertexBuffer9 **o, HANDLE *sh) {
    (void)d; (void)len; (void)fvf; (void)o; (void)sh; rEX.calls++; rEX.usage = u; rEX.pool = p; return D3D_OK;
}
static HRESULT WINAPI rec_ExIB(IDirect3DDevice9 *d, UINT len, DWORD u, D3DFORMAT f, D3DPOOL p, IDirect3DIndexBuffer9 **o, HANDLE *sh) {
    (void)d; (void)len; (void)f; (void)o; (void)sh; rEX.calls++; rEX.usage = u; rEX.pool = p; return D3D_OK;
}
static HRESULT g_exPresentHr;
static HRESULT WINAPI rec_ExPresent(IDirect3DDevice9 *d, const RECT *s, const RECT *t, HWND w, const RGNDATA *g) {
    (void)d; (void)s; (void)t; (void)w; (void)g; rPR.calls++; return g_exPresentHr;
}
static HRESULT WINAPI rec_ExTestCoop(IDirect3DDevice9 *d) { (void)d; return g_exPresentHr; }
static HRESULT WINAPI fd_QI_ex(IDirect3DDevice9 *d, REFIID iid, void **o) {
    if (IsEqualGUID(iid, &k_IID_Dev9Ex)) { *o = d; return S_OK; }
    *o = NULL; return E_NOINTERFACE;
}
static HRESULT WINAPI fd_QI_plain(IDirect3DDevice9 *d, REFIID iid, void **o) { (void)d; (void)iid; *o = NULL; return E_NOINTERFACE; }
static ULONG WINAPI fd_Release(IDirect3DDevice9 *d) { (void)d; return 1; }
TEST(t_d3d9ex) {
    /* pool mapping */
    DWORD u = D3DUSAGE_AUTOGENMIPMAP; D3DPOOL p = D3DPOOL_MANAGED;
    CHECK_I(ex_map(1, &u, &p), 1); CHECK_I(p, D3DPOOL_DEFAULT); CHECK_I(u, D3DUSAGE_AUTOGENMIPMAP | D3DUSAGE_DYNAMIC);
    u = D3DUSAGE_WRITEONLY; p = D3DPOOL_MANAGED;
    CHECK_I(ex_map(0, &u, &p), 1); CHECK_I(p, D3DPOOL_DEFAULT); CHECK_I(u, D3DUSAGE_WRITEONLY);   /* buffers stay static */
    u = 0; p = D3DPOOL_SYSTEMMEM;
    CHECK_I(ex_map(1, &u, &p), 0); CHECK_I(p, D3DPOOL_SYSTEMMEM); CHECK_I(u, 0);
    p = D3DPOOL_DEFAULT; u = D3DUSAGE_RENDERTARGET;
    CHECK_I(ex_map(1, &u, &p), 0); CHECK_I(u, D3DUSAGE_RENDERTARGET);

    /* proxy.c: the game's Direct3DCreate9 call is Kernel.dll's (here g_kernelBuf as "Kernel.dll"): a return address into
       it, right after a call, within the scanned stack slots */
    {
        BYTE *kb = g_kernelBuf; UINT_PTR lo = (UINT_PTR)kb, hi = lo + sizeof g_kernelBuf;
        kb[0x2000] = 0xe8;                                   /* call rel32: returns to +0x2005 */
        kb[0x3000] = 0xff; kb[0x3001] = 0x15;                /* call [abs]: returns to +0x3006 */
        kb[0x4000] = 0xff; kb[0x4001] = 0xd0;                /* call eax: returns to +0x4002 */
        void *stk[32] = {0};
        stk[0] = (void *)t_helpers; stk[1] = (void *)0x1234; stk[2] = kb + 0x2005;   /* a shim's frames, then Kernel */
        CHECK_I(kernel_create9_call(stk, 32, lo, hi), 1);
        CHECK_I(kernel_create9_call(stk, 2, lo, hi), 0);                               /* beyond the scan */
        stk[2] = kb + 0x3006; CHECK_I(kernel_create9_call(stk, 32, lo, hi), 1);
        stk[2] = kb + 0x4002; CHECK_I(kernel_create9_call(stk, 32, lo, hi), 1);
        stk[2] = kb + 0x2006; CHECK_I(kernel_create9_call(stk, 32, lo, hi), 0);        /* not after a call */
        stk[2] = (void *)t_helpers; CHECK_I(kernel_create9_call(stk, 32, lo, hi), 0); /* outside Kernel */
        CHECK_I(kernel_create9_call(stk, 32, 0, 0), 1);                               /* no Kernel.dll: everyone */
        memset(kb + 0x2000, 0, 0x2010);
    }
    cfg.d3d9ex = 1; cfg.enabled = 1; g_kernel = (UINT_PTR)g_kernelBuf;

    /* uifilter.c: linear flag for the UI loaders' textures only, and with UiFilter=1 only when the interface is scaled */
    {
        int oldUi = cfg.ui_filter, oldOw = cfg.out_w, oldOh = cfg.out_h, oldSs = cfg.supersample, oldWs = cfg.widescreen;
        LONG oldBb = g_bbW, oldReal = g_realW;
        CHECK_I(uif_site(0x0050d9e0 + 0x40), 0); CHECK_I(uif_site(0x004cc320 + 0x100), 1); CHECK_I(uif_site(0x004d0e00), 5);
        CHECK_I(uif_site(0x004d0ec0), -1); CHECK_I(uif_site(0x004cc5d0), -1); CHECK_I(uif_site(0x00401000), -1);
        cfg.ui_filter = 0; CHECK_I(uif_flags(0x21, 0x0050da50), 0x21);                         /* off */
        cfg.ui_filter = 2; CHECK_I(uif_flags(0x21, 0x0050da50), 0x29);                         /* always */
        CHECK_I(uif_flags(0x40, 0x00501234), 0x40);                                            /* not a UI loader */
        cfg.ui_filter = 1; g_bbW = 1920; g_realW = 0;
        CHECK_I(uif_flags(0x21, 0x0050da50), 0x21);                                            /* not scaled */
        g_realW = 2560; CHECK_I(uif_flags(0x21, 0x0050da50), 0x29);                            /* output scaled */
        CHECK_I(uif_flags(0x29, 0x004cf600), 0x29);                                            /* already linear */
        g_bbW = 0; g_realW = 0; cfg.out_w = cfg.out_h = 0; cfg.supersample = 1; cfg.widescreen = 0;
        CHECK_I(uif_flags(0x21, 0x0050da50), 0x21);                                            /* no device: settings say no */
        cfg.out_w = cfg.out_h = -1; CHECK_I(uif_flags(0x21, 0x0050da50), 0x29);                /* settings say scaled */
        cfg.ui_filter = oldUi; cfg.out_w = oldOw; cfg.out_h = oldOh; cfg.supersample = oldSs; cfg.widescreen = oldWs;
        g_bbW = oldBb; g_realW = oldReal;
    }

    /* the game's device: QueryInterface decides; hooks already "installed" (o_ExCreateTexture set) */
    SET_ORIG(o_ExCreateTexture, rec_ExTex); SET_ORIG(o_ExCreateCube, rec_ExCube); SET_ORIG(o_ExCreateVolume, rec_ExVol);
    SET_ORIG(o_ExCreateVB, rec_ExVB); SET_ORIG(o_ExCreateIB, rec_ExIB); SET_ORIG(o_ExTestCoop, rec_ExTestCoop);
    void *oldQI = (void *)fakeDevVt.QueryInterface, *oldRel = (void *)fakeDevVt.Release;
    fakeDevVt.QueryInterface = fd_QI_plain; fakeDevVt.Release = fd_Release;
    g_exDevice = 1;
    ex_device_created(&fakeDev, (void **)&fakeDevVt);
    CHECK_I(g_exDevice, 0);
    fakeDevVt.QueryInterface = fd_QI_ex;
    ex_device_created(&fakeDev, (void **)&fakeDevVt);
    CHECK_I(g_exDevice, 1);
    cfg.d3d9ex = 0; g_exDevice = 0;
    ex_device_created(&fakeDev, (void **)&fakeDevVt);         /* option off: nothing */
    CHECK_I(g_exDevice, 0);
    *(void **)&fakeDevVt.QueryInterface = oldQI; *(void **)&fakeDevVt.Release = oldRel;
    cfg.d3d9ex = 1; g_exDevice = 1; g_dev = &fakeDev;

    /* creation detours */
    LONG moved = g_exMoved[EXK_TEX];
    memset(&rEX, 0, sizeof rEX);
    h_ExCreateTexture(&fakeDev, 64, 64, 0, 0, D3DFMT_DXT1, D3DPOOL_MANAGED, NULL, NULL);
    CHECK_I(rEX.calls, 1); CHECK_I(rEX.pool, D3DPOOL_DEFAULT); CHECK_I(rEX.usage, D3DUSAGE_DYNAMIC);
    CHECK_I(g_exMoved[EXK_TEX], moved + 1);
    h_ExCreateTexture(&fakeDev, 64, 64, 1, D3DUSAGE_RENDERTARGET, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, NULL, NULL);
    CHECK_I(rEX.pool, D3DPOOL_DEFAULT); CHECK_I(rEX.usage, D3DUSAGE_RENDERTARGET);
    h_ExCreateTexture(&fakeDev, 64, 64, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_SYSTEMMEM, NULL, NULL);
    CHECK_I(rEX.pool, D3DPOOL_SYSTEMMEM); CHECK_I(rEX.usage, 0);
    IDirect3DDevice9 other = {&fakeDevVt};                     /* other device (the intro's): untouched */
    h_ExCreateTexture(&other, 64, 64, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, NULL, NULL);
    CHECK_I(rEX.pool, D3DPOOL_MANAGED);
    g_exDevice = 0;                                             /* plain game device: untouched */
    h_ExCreateTexture(&fakeDev, 64, 64, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, NULL, NULL);
    CHECK_I(rEX.pool, D3DPOOL_MANAGED);
    g_exDevice = 1;
    /* a format without dynamic support: retried as a static default texture */
    LONG st = g_exStatic;
    rEX.failDynamic = 1; rEX.calls = 0;
    HRESULT hr = h_ExCreateTexture(&fakeDev, 32, 32, 1, 0, D3DFMT_L8, D3DPOOL_MANAGED, NULL, NULL);
    CHECK_I(hr, D3D_OK); CHECK_I(rEX.calls, 2); CHECK_I(rEX.pool, D3DPOOL_DEFAULT); CHECK_I(rEX.usage, 0);
    CHECK_I(g_exStatic, st + 1);
    rEX.failDynamic = 0;
    h_ExCreateCube(&fakeDev, 16, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, NULL, NULL);
    CHECK_I(rEX.pool, D3DPOOL_DEFAULT); CHECK_I(rEX.usage, D3DUSAGE_DYNAMIC);
    h_ExCreateVolume(&fakeDev, 16, 16, 16, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, NULL, NULL);
    CHECK_I(rEX.pool, D3DPOOL_DEFAULT); CHECK_I(rEX.usage, D3DUSAGE_DYNAMIC);
    h_ExCreateVB(&fakeDev, 1024, D3DUSAGE_WRITEONLY, D3DFVF_XYZ, D3DPOOL_MANAGED, NULL, NULL);
    CHECK_I(rEX.pool, D3DPOOL_DEFAULT); CHECK_I(rEX.usage, D3DUSAGE_WRITEONLY);
    h_ExCreateVB(&fakeDev, 1024, D3DUSAGE_DYNAMIC | D3DUSAGE_WRITEONLY, D3DFVF_XYZ, D3DPOOL_DEFAULT, NULL, NULL);
    CHECK_I(rEX.pool, D3DPOOL_DEFAULT); CHECK_I(rEX.usage, D3DUSAGE_DYNAMIC | D3DUSAGE_WRITEONLY);
    h_ExCreateIB(&fakeDev, 1024, 0, D3DFMT_INDEX16, D3DPOOL_MANAGED, NULL, NULL);
    CHECK_I(rEX.pool, D3DPOOL_DEFAULT); CHECK_I(rEX.usage, 0);

    /* 9Ex Present codes the game doesn't know become D3D_OK; errors pass */
    CHECK_I(ex_present_result(S_PRESENT_OCCLUDED), D3D_OK);
    CHECK_I(ex_present_result(S_PRESENT_MODE_CHANGED), D3D_OK);
    CHECK_I(ex_present_result(D3DERR_DEVICELOST), D3DERR_DEVICELOST);
    CHECK_I(ex_present_result(D3D_OK), D3D_OK);
    g_hwnd = g_testWnd;
    SET_ORIG(o_Present, rec_ExPresent); SET_ORIG(o_Clear, rec_Clear); SET_ORIG(o_SetViewport, rec_SetViewport);
    g_exPresentHr = S_PRESENT_OCCLUDED;
    CHECK_I(h_Present(&fakeDev, NULL, NULL, NULL, NULL), D3D_OK);
    CHECK_I(h_ExTestCoop(&fakeDev), D3D_OK);
    CHECK_I(h_ExTestCoop(&other), S_PRESENT_OCCLUDED);           /* other devices: as they are */
    CHECK_I(h_Present(&other, NULL, NULL, NULL, NULL), S_PRESENT_OCCLUDED);
    g_exDevice = 0;                                             /* plain device: as it is */
    CHECK_I(h_Present(&fakeDev, NULL, NULL, NULL, NULL), S_PRESENT_OCCLUDED);
    g_exDevice = 1;
    g_exPresentHr = D3DERR_DEVICEREMOVED;
    CHECK_I(h_Present(&fakeDev, NULL, NULL, NULL, NULL), D3DERR_DEVICEREMOVED);
    ex_report();
    g_exDevice = 0;
}

/* D3D9Ex=1's texture table (ex.c): 3000 fake textures in, every other one out (backward-shift deletes), the
   rest still found; re-adding an address replaces its entry. */
static DWORD WINAPI ft_GetLevelCount(IDirect3DTexture9 *t) { (void)t; return 3; }
TEST(t_d3d9ex_table) {
    static IDirect3DTexture9Vtbl fv;
    fv.GetLevelCount = ft_GetLevelCount;
    enum { N = 3000 };
    IDirect3DTexture9 *t = calloc(N, sizeof *t);
    LONG n0 = g_extN;
    for (int i = 0; i < N; i++) { t[i].lpVtbl = &fv; CHECK(ext_add(&t[i], 64, 32, D3DFMT_DXT1) != NULL); }
    CHECK_I(g_extN, n0 + N);
    EnterCriticalSection(&g_extCs);
    ExTex *e = ext_find(&t[7]);
    CHECK(e && e->w == 64 && e->h == 32 && e->levels == 3 && !e->s);
    for (int i = 0; i < N; i += 2) { e = ext_find(&t[i]); CHECK(e != NULL); if (e) ext_remove(e); }
    int found = 0, gone = 0;
    for (int i = 0; i < N; i++) { e = ext_find(&t[i]); if (i & 1) found += e && e->t == &t[i]; else gone += !e; }
    LeaveCriticalSection(&g_extCs);
    CHECK_I(found, N / 2); CHECK_I(gone, N / 2);
    CHECK_I(g_extN, n0 + N / 2);
    CHECK(ext_add(&t[1], 8, 8, D3DFMT_A8R8G8B8) != NULL);    /* address reused */
    CHECK_I(g_extN, n0 + N / 2);
    EnterCriticalSection(&g_extCs);
    e = ext_find(&t[1]);
    CHECK(e && e->w == 8);
    for (int i = 1; i < N; i += 2) if ((e = ext_find(&t[i]))) ext_remove(e);
    LeaveCriticalSection(&g_extCs);
    CHECK_I(g_extN, n0);
    /* the runtime-caller check */
    g_rtLo = 0x10000; g_rtHi = 0x20000;
    CHECK_I(ex_runtime_call((void *)0x10000), 1); CHECK_I(ex_runtime_call((void *)0x1ffff), 1);
    CHECK_I(ex_runtime_call((void *)0x20000), 0); CHECK_I(ex_runtime_call((void *)0xffff), 0);
    g_rtLo = g_rtHi = 0;
    free(t);
}

static LONG CALLBACK test_crash(EXCEPTION_POINTERS *e) {
    if (e->ExceptionRecord->ExceptionCode != EXCEPTION_ACCESS_VIOLATION) return EXCEPTION_CONTINUE_SEARCH;
    printf("CRASH in [%s] at %p (address %p, unit.exe at %p); symbolize with llvm-symbolizer --obj=unit.exe\n", g_test,
           e->ExceptionRecord->ExceptionAddress, (void *)e->ExceptionRecord->ExceptionInformation[1], (void *)GetModuleHandleA(NULL));
    ExitProcess(3);
}
#include "dxt_tests.h"
#include "loadfast_tests.h"
#include "memory_tests.h"

int main(int argc, char **argv) {
    g_verbose = argc > 1 && !strcmp(argv[1], "-v");
    setvbuf(stdout, NULL, _IONBF, 0);
    AddVectoredExceptionHandler(1, test_crash);
    HMODULE self = GetModuleHandleA(NULL);
    IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)((BYTE *)self + ((IMAGE_DOS_HEADER *)self)->e_lfanew);
    g_testLo = (UINT_PTR)self; g_testHi = g_testLo + nt->OptionalHeader.SizeOfImage;
    if (g_testLo <= 0x00600000) { printf("unit.exe must not load at sh3.exe's addresses (base %p)\n", (void *)self); return 2; }
    GetModuleFileNameA(self, g_iniPath, MAX_PATH);
    lstrcpyA(strrchr(g_iniPath, '\\') + 1, "sh3fix.ini");
    InitializeCriticalSection(&g_lock);
    QueryPerformanceFrequency(&g_qpf); QueryPerformanceCounter(&g_t0);
    g_log = fopen("unit_sh3fix.log", "w");
    fake_d3d_init();
    WNDCLASSA wc = {0}; wc.lpfnWndProc = test_wndproc; wc.hInstance = self; wc.lpszClassName = "sh3fix-test";
    RegisterClassA(&wc);
    g_testWnd = CreateWindowExA(0, "sh3fix-test", "", WS_POPUP, 0, 0, 2000, 1000, NULL, NULL, self, NULL);

    RUN(t_ws_k);
    RUN(t_set_parameters);
    RUN(t_set_parameters_stub);
    RUN(t_sun_halo_marker);
    RUN(t_sun_halo_strength);
    RUN(t_draw_bitmap);
    RUN(t_parked_crew_bars);
    RUN(t_draw_primitive);
    RUN(t_ui_clip);
    RUN(t_map_viewport);
    RUN(t_set_viewport_clear);
    RUN(t_runtime_calls_pass_through);
    RUN(t_anisotropic_sampler);
    RUN(t_present);
    RUN(t_patch_checked);
    RUN(t_skip_intro);
    RUN(t_log_memory);
    RUN(t_loading);
    RUN(t_fast_binding);
    RUN(t_sun_probe);
    RUN(t_scale_particles);
    RUN(t_sun_count);
    RUN(t_ws_enter_leave);
    RUN(t_present_params);
    RUN(t_loading_screen);
    RUN(t_sound_buffer);
    RUN(t_mouse_remap);
    RUN(t_intersect_screen);
    RUN(t_dxt_single_colour);
    RUN(t_dxt_quality);
    RUN(t_dxt_threads);
    RUN(t_dxt_convert_and_box);
    RUN(t_dxt_hooks);
    RUN(t_loader_lookup);
    RUN(t_loadfast_vc_opt);
    RUN(t_loadfast_weld);
    RUN(t_loadfast_vc_stub);
    RUN(t_loadfast_tga_rle);
    RUN(t_loadfast_pixels);
    RUN(t_focus);
    RUN(t_clip_follows_foreground);
    RUN(t_clip_events);
    RUN(t_clip_off);
    RUN(t_ll_hook_relay);
    RUN(t_ll_hook_loader_lock);
    RUN(t_ll_hook_wide);
    RUN(t_ll_hook_no_thread);
    RUN(t_ll_hook_post_fails);
    RUN(t_ll_hook_not_taken);
    RUN(t_ll_hook_race);
    RUN(t_game_size);
    RUN(t_menu_files);
    RUN(t_scene_effects);
    RUN(t_helpers);
    RUN(t_monitor_matches);
    RUN(t_pick_monitor);
    RUN(t_config_defaults);
    RUN(t_config_values);
    RUN(t_d3d9ex);
    RUN(t_d3d9ex_table);
    RUN(t_post_view);
    RUN(t_post_ao);
    RUN(t_soft_particles);
    RUN(t_flip_model);
    RUN(t_mem_hash);
    RUN(t_mem_share);
    RUN(t_mem_compress);
    RUN(t_mem_mesh);
    RUN(t_mem_owners);
    RUN(t_mem_lfh);

    DestroyWindow(g_testWnd);
    printf("%d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
