// interface.c - the game's 2D layer in widescreen mode: interface clipping (ClipInterface), full-screen overlays
// (WidenOverlays), the crew screen's damage atlases (HideDamageSprites) and left-edge slide-out panels (SlideOutsToEdge).
// Hooks Kernel's sCamera 2D entry points. See docs/sh3fix.md.
#include "sh3fix.h"

/* Interface clipping: Kernel's 2D/interface entry points (sCamera::DrawBitmap, DrawPrimitive, Begin/EndDrawPrimitive,
   WriteText, MoveTo2D/LineTo2D, EndLines) all flush through Kernel's FUN_10011bc0, which the 3D renderers
   (LowRender, RenderStripList) share. While one of the interface entry points runs, a scissor rectangle limits
   drawing to the centred interface region, so interface items the game parks outside the virtual screen
   (sliding pages, map grid, crew sprites) don't show in the widened side areas. */
static int g_uiDepth;
void ui_enter(void) {
    if (g_uiDepth++ || !g_dev || !ws_on() || !cfg.clip_interface) return;
    float s = (float)g_realH / (float)g_bbH;
    LONG cw = (LONG)(g_bbW * s + 0.5f), off = (g_realW - cw) / 2;
    RECT r = {off, 0, off + cw, g_realH};
    IDirect3DDevice9_SetScissorRect(g_dev, &r);
    IDirect3DDevice9_SetRenderState(g_dev, D3DRS_SCISSORTESTENABLE, TRUE);
}
void ui_leave(void) {
    if (--g_uiDepth || !g_dev || !ws_on() || !cfg.clip_interface) return;
    IDirect3DDevice9_SetRenderState(g_dev, D3DRS_SCISSORTESTENABLE, FALSE);
}

static BYTE *cam_texture(void *cam, BYTE **matOut) {
    BYTE *mat = FIELD(cam, CAM_MATERIAL, BYTE *);
    if (matOut) *matOut = mat;
    return mat ? FIELD(mat, MAT_TEXTURE, BYTE *) : NULL;
}

/* Crew/damage screen ("Page barracks"): the compartment-state atlases (data/menu/data/damage/comp-*.tga, e.g.
   comp-7.tga 1024x1024: every compartment cutaway in each damage colour) are drawn left of the 16:9 frame, where
   they only show on a wider screen. With HideDamageSprites, a DrawBitmap from a .../damage/ texture lying entirely
   outside 0..W horizontally, or drawn with w/h <= 0, is skipped. */
static int damage_texture(BYTE *tex) {
    /* Only real sTexture objects (vtable check, seen in the Kernel sTexture::globallist walk); no IsBad*Ptr probing. */
    if (!tex || !g_kernel || *(UINT_PTR *)tex != g_kernel + KERNEL_STEXTURE_VT) return 0;
    const char *n = FIELD(tex, TEX_NAME, const char *);
    if (!n) return 0;
    char b[264]; int i;
    for (i = 0; n[i] && i < 260; i++) b[i] = (char)(n[i] == '\\' ? '/' : (n[i] >= 'A' && n[i] <= 'Z' ? n[i] + 32 : n[i]));
    b[i] = 0;
    return strstr(b, "menu/data/damage/") != NULL;
}

/* sCamera::DrawBitmap(x, y, w, h, z, r, g, b, a, u0, v0, u1, v1), x/y/w/h in game pixels (sh3.exe's FPS counter,
   0x00401e2b: (475, top, 60, 12, -1, 1,1,1,1, 0,0,1,1)). Texture width: Kernel!0x100146b0.
   Full-screen overlays laid out as Pos=0,1080,1920,1080 (dialog/radio-message dimming with the 4x4 50% black
   Layout/Bkgr.tga, night filter) cover only the centred 16:9 area of a widened camera. With WidenOverlays, a quad
   spanning the whole game width on a widened camera is stretched to the visible width when its texture is at most
   512 px wide (plain fills, filters); 1920-wide pictures (menu backgrounds, periscope/UZO masks) keep their size. */
typedef struct { float f[13]; } F13;
/* Two unused-looking crew progress bars are parked outside the 16:9 canvas. Suppress only their
   draw while they retain the exact zero-sized parked geometry; later repositioning remains functional. */
static void (__thiscall *o_CrewBarDraw)(void *, void *);
static void __fastcall h_CrewBarDraw(void *self, void *edx, void *camera) {
    (void)edx;
    unsigned id = FIELD(self, 0x0c, unsigned);
    if (cfg.hide_damage_sprites && wide_cam_k(camera) > 1.0f &&
        (id == 0x670000cfu || id == 0x670000d0u) &&
        FIELD(self, 0x78, float) == -100.0f && FIELD(self, 0x7c, float) == 668.0f &&
        FIELD(self, 0x84, float) == 0.0f && FIELD(self, 0x88, float) == 0.0f) {
        static int logged;
        if (logged++ < 2) slog("widescreen: parked crew progress bar hidden: %08x", id);
        return;
    }
    o_CrewBarDraw(self, camera);
}
static void (__thiscall *o_DrawBitmap)(void *, F13);
static void __fastcall h_DrawBitmap(void *self, void *edx, F13 a) {
    (void)edx;
    /* Parked compartment items (Pos -1,-1,0,0) arrive as (-1,-1, 0x0): with w <= 0 Kernel takes the texture's own
       size, so the whole atlas is drawn left of the frame (OAE log 2026-12-04: comp-2.tga from sh3.exe!0x004cd616). */
    if (cfg.hide_damage_sprites && g_bbW > 0 && wide_cam_k(self) > 1.0f
        && (a.f[2] <= 0.0f || a.f[3] <= 0.0f || a.f[0] + a.f[2] <= 0.0f || a.f[0] >= (float)g_bbW)) {
        BYTE *tex = cam_texture(self, NULL);
        if (damage_texture(tex)) {
            static int logged;
            if (logged < 8) {
                logged++;
                slog("damage sprite hidden: %s %.0f,%.0f %.0fx%.0f from %p", FIELD(tex, TEX_NAME, const char *),
                     a.f[0], a.f[1], a.f[2], a.f[3], __builtin_return_address(0));
            }
            return;
        }
    }
    float k = cfg.widen_overlays ? wide_cam_k(self) : 1.0f;
    if (k > 1.0f && g_bbW > 0 && a.f[2] > 0.0f && a.f[0] <= 1.0f && a.f[0] + a.f[2] >= (float)g_bbW - 1.0f) {
        BYTE *mat, *tex = cam_texture(self, &mat);
        int tw = tex ? FIELD(tex, TEX_W, int) : 0, th = tex ? FIELD(tex, TEX_H, int) : 0;
        int widen = mat && tw <= 512;
        {   /* diagnostics: each distinct full-width overlay once (capped) */
            static struct { void *ret; int tw, th; float y, h; } seen[48]; static int n;
            struct { void *ret; int tw, th; float y, h; } cur = {__builtin_return_address(0), tw, th, a.f[1], a.f[3]};
            if (seen_first(seen, &n, 48, &cur, sizeof cur))
                dlog("overlay %s: DrawBitmap %.0f,%.0f %.0fx%.0f rgba %.2f,%.2f,%.2f,%.2f tex %dx%d from %p",
                     widen ? "widened" : "kept", a.f[0], a.f[1], a.f[2], a.f[3], a.f[5], a.f[6], a.f[7], a.f[8], tw, th, cur.ret);
        }
        if (widen) {
            float extra = (float)g_bbW * (k - 1.0f) * 0.5f;
            a.f[0] -= extra;
            a.f[2] += 2.0f * extra;
        }
    }
    ui_enter(); o_DrawBitmap(self, a); ui_leave();
}

/* Full-screen quads drawn as points: sCamera::DrawPrimitive(sPoint **pts, bool screen). The underwater tint
   (sh3.exe!0x004d90f0, point table sh3.exe!0x0053d2c0 -> points at 0x005666f0, stride 0x3c: x, y, z, rgba) is a
   quad with corners x = 0 / 1920, y = 0 / 1080 in game pixels (runtime read, OAE 2026-12-04), set once and only
   recoloured per frame. With WidenOverlays, a 4-point quad whose points all lie in sh3.exe's image (safe to read)
   and whose x are all exactly 0 or the game width is widened for the call and restored afterwards. Inside the scene
   blit (WidenSceneEffects) the same is done for the quad on the blit's stack. */
static void (__thiscall *o_DrawPrimitive2D)(void *, void *, int);
static void __fastcall h_DrawPrimitive2D(void *self, void *edx, void *pts, int b) {
    (void)edx;
    int blit = g_inSceneBlit && cfg.widen_scene_effects;   /* scene render target drawn back (stack points) */
    float k = (cfg.widen_overlays || blit) && (b & 0xff) ? wide_cam_k(self) : 1.0f;
    float *pp[4] = {0};
    int n = 0;
    /* Full width = the game width, or the camera's own viewport width in pixels: inside the GameRenderTarget pass
       the tint quad is sized to the 1024-px texture (seen from sh3.exe!0x004d9855). */
    float W = (float)g_bbW;
    if (k > 1.0f && pts && g_bbW > 0 && (blit || ((UINT_PTR)pts >= g_exeLo && (UINT_PTR)pts + 16 <= g_exeHi))) {
        float **arr = (float **)pts;
        int lo = 0, hi = 0;
        for (n = 0; n < 4; n++) {
            float *q = arr[n];
            if (!blit && ((UINT_PTR)q < g_exeLo || (UINT_PTR)q + 8 > g_exeHi)) break;
            if (blit && (!q || !readable(q, 8))) break;
            if (n == 0 && g_rtCam == self) {   /* texture pass: use the camera's viewport width */
                int vw = FIELD(self, CAM_VP_X1, int) - FIELD(self, CAM_VP_X0, int);
                if (vw > 0) W = (float)vw;
            }
            if (q[0] == 0.0f) lo++; else if (q[0] == W || q[0] == (float)g_bbW) { hi++; W = q[0]; } else break;
            pp[n] = q;
        }
        if (n != 4 || lo != 2 || hi != 2) n = 0;
    }
    if (n == 4) {
        static void *seen[16]; static int ns;
        if (seen_first(seen, &ns, 16, &pts, sizeof pts))
            dlog("overlay widened: DrawPrimitive quad %p (0..%.0f) from %p", pts, W, __builtin_return_address(0));
        float extra = W * (k - 1.0f) * 0.5f;
        for (int i = 0; i < 4; i++) pp[i][0] = pp[i][0] == 0.0f ? -extra : W + extra;
        ui_enter(); o_DrawPrimitive2D(self, pts, b); ui_leave();
        for (int i = 0; i < 4; i++) pp[i][0] = pp[i][0] < 0.0f ? 0.0f : W;
        return;
    }
    ui_enter(); o_DrawPrimitive2D(self, pts, b); ui_leave();
}

/* The other 2D entry points only get the interface clip. */
static void (__thiscall *o_WriteText)(void *, int, int, int, char *, unsigned, int);
static void __fastcall h_WriteText(void *self, void *edx, int a, int b, int c, char *t, unsigned d, int e) { (void)edx; ui_enter(); o_WriteText(self, a, b, c, t, d, e); ui_leave(); }
static void (__thiscall *o_MoveTo2Di)(void *, float, float, unsigned);
static void __fastcall h_MoveTo2Di(void *self, void *edx, float x, float y, unsigned c) { (void)edx; ui_enter(); o_MoveTo2Di(self, x, y, c); ui_leave(); }
static void (__thiscall *o_LineTo2Di)(void *, float, float, unsigned);
static void __fastcall h_LineTo2Di(void *self, void *edx, float x, float y, unsigned c) { (void)edx; ui_enter(); o_LineTo2Di(self, x, y, c); ui_leave(); }
static void (__thiscall *o_MoveTo2Dq)(void *, float, float, void *);
static void __fastcall h_MoveTo2Dq(void *self, void *edx, float x, float y, void *q) { (void)edx; ui_enter(); o_MoveTo2Dq(self, x, y, q); ui_leave(); }
static void (__thiscall *o_LineTo2Dq)(void *, float, float, void *);
static void __fastcall h_LineTo2Dq(void *self, void *edx, float x, float y, void *q) { (void)edx; ui_enter(); o_LineTo2Dq(self, x, y, q); ui_leave(); }
static void (__thiscall *o_EndDrawPrimitive)(void *);
static void __fastcall h_EndDrawPrimitive(void *self, void *edx) { (void)edx; ui_enter(); o_EndDrawPrimitive(self); ui_leave(); }
static void (__thiscall *o_EndLines)(void *);
static void __fastcall h_EndLines(void *self, void *edx) { (void)edx; ui_enter(); o_EndLines(self); ui_leave(); }

void install_interface_hooks(void) {
    if (cfg.hide_damage_sprites)
        hook_checked("widescreen: parked crew bars sh3.exe!0x0044a2b0", (void *)0x0044a2b0,
                     "\x81\xec\x38\x01\x00\x00\x56\x8b\xf1", 9, 0x688, "\xc2\x04\x00", 3,
                     (void *)h_CrewBarDraw, &o_CrewBarDraw);
    static const struct { const char *sym; void *det; void *orig; } T[] = {
        {"?DrawBitmap@sCamera@@QAEXMMMMMMMMMMMMM@Z", (void *)h_DrawBitmap, &o_DrawBitmap},
        {"?DrawPrimitive@sCamera@@QAEXPAPAUsPoint@@_N@Z", (void *)h_DrawPrimitive2D, &o_DrawPrimitive2D},
        {"?WriteText@sCamera@@QAEXHHHPADIH@Z", (void *)h_WriteText, &o_WriteText},
        {"?MoveTo2D@sCamera@@QAEXMMI@Z", (void *)h_MoveTo2Di, &o_MoveTo2Di},
        {"?LineTo2D@sCamera@@QAEXMMI@Z", (void *)h_LineTo2Di, &o_LineTo2Di},
        {"?MoveTo2D@sCamera@@QAEXMMPAUQuat@@@Z", (void *)h_MoveTo2Dq, &o_MoveTo2Dq},
        {"?LineTo2D@sCamera@@QAEXMMPAUQuat@@@Z", (void *)h_LineTo2Dq, &o_LineTo2Dq},
        {"?EndDrawPrimitive@sCamera@@QAEXXZ", (void *)h_EndDrawPrimitive, &o_EndDrawPrimitive},
        {"?EndLines@sCamera@@QAEXXZ", (void *)h_EndLines, &o_EndLines},
    };
    int ok = 0;
    for (unsigned i = 0; i < sizeof T / sizeof T[0]; i++) {
        if (hook_export((HMODULE)g_kernel, T[i].sym, T[i].det, T[i].orig) == MH_OK) ok++;
        else slog("widescreen: UI clip hook %s failed", T[i].sym);
    }
    slog("widescreen: %d/%u interface clip hooks", ok, (unsigned)(sizeof T / sizeof T[0]));
}

/* Left-edge slide-outs: menu groups with a negative HorizSlide (OAE: station toolbar "Group shortcuts"
   0x3F020000 -54, gauge panel "FBAC levels slideout" 0x3F420000 -512; GWX-KC: the toolbar, -24) are laid out against
   x = 0 of the 16:9 frame and hide by sliding left, which on a wider screen parks them in the visible side area.
   The slide is relative: FUN_004d48f0 steps the group's x (ITEM_X) by the slide delta (HorizSlide stored at
   ITEM_HSLIDE by the menu loader, sh3.exe!0x00404c7f; hover test FUN_004ce710 uses the current rect and the rect at
   the target offset). Moving ITEM_X left by the side width once moves both states to the real screen edge.
   Items are found with the game object's FindItem (vtable GAME_FINDITEM_VT = sh3.exe!0x004cb840, thiscall(id, 0,
   quiet), ret 0xc; quiet=0 shows an error box for a missing id). Called from Present until every group is moved. */
typedef void *(__thiscall *FindItem_t)(void *, unsigned, void *, int);
void slideouts_to_edge(void) {
    static unsigned ids[33]; static float dir[33]; static int nids = -1, tries;
    static unsigned done[33]; static int ndone;
    if (!cfg.widescreen || !cfg.slideouts_to_edge || !g_game || !ws_on() || g_exeLo != 0x400000 || g_bbH <= 0) return;
    if (nids < 0) {   /* read the groups once from the menu layout the game loaded */
        nids = 0;
        FILE *f = fopen(menu_path(), "rb");
        if (!f) { slog("slide-outs: %s not readable", menu_path()); return; }
        char line[256]; unsigned id = 0;
        /* Parked panels: the stopwatch (OAE group, GWX dial) at x=1890..1893, GWX's clock at x=-300 and GWX's chart
           tabs/sheets (group "Charts" 0x3F002000, x=1466 inside "Group messages" 0x3F040000 at x=394, so 1860 in the
           frame) sit at or beyond the 16:9 edge and are dragged in. Which side comes from this game's own layout, so
           OAE's clock (inside the frame, x=1244) stays put. An item with a parent is judged by its absolute x. */
        static const struct { unsigned id, parent; } PARKED[] = {{0x3FF00000, 0}, {0x3FE00000, 0}, {0x3F002000, 0x3F040000}};
        float parentx[sizeof PARKED / sizeof PARKED[0]] = {0};
        while (fgets(line, sizeof line, f)) {
            if (line[0] == '[') id = 0;
            else if (!_strnicmp(line, "ItemID=", 7)) id = (unsigned)strtoul(line + 7, NULL, 0);
            else if (!_strnicmp(line, "HorizSlide=", 11) && id && atof(line + 11) < 0.0 && nids < 32) { dir[nids] = -1.0f; ids[nids++] = id; }
            else if (!_strnicmp(line, "Pos=", 4) && id && cfg.parked_to_edge && nids < 32) {
                float px, py, pw, ph; int k;
                if (sscanf(line + 4, "%f,%f,%f,%f", &px, &py, &pw, &ph) == 4) {
                    for (k = 0; k < (int)(sizeof PARKED / sizeof PARKED[0]); k++) {
                        if (PARKED[k].parent && PARKED[k].parent == id) parentx[k] = px;   /* the parent comes first in the file */
                        if (PARKED[k].id != id) continue;
                        float ax = px + parentx[k];
                        if (ax >= (float)g_bbW - 100.0f) { dir[nids] = 1.0f; ids[nids++] = id; }
                        else if (ax + pw <= 100.0f) { dir[nids] = -1.0f; ids[nids++] = id; }
                    }
                }
            }
        }
        fclose(f);
        slog("slide-outs: %d group(s) to move in %s", nids, menu_path());
    }
    if (ndone >= nids || tries > 2000) return;
    tries++;
    float extra = ((float)g_realW / (float)g_realH * (float)g_bbH - (float)g_bbW) * 0.5f;
    if (extra < 1.0f) return;
    FindItem_t find = (FindItem_t)(*(void ***)g_game)[GAME_FINDITEM_VT / 4];
    if ((UINT_PTR)find < g_exeLo || (UINT_PTR)find >= g_exeHi) return;
    for (int i = 0; i < nids; i++) {
        int j;
        for (j = 0; j < ndone; j++) if (done[j] == ids[i]) break;
        if (j < ndone) continue;
        BYTE *it = (BYTE *)find(g_game, ids[i], NULL, 1);
        if (!it) continue;
        float *x = &FIELD(it, ITEM_X, float);
        slog("slide-outs: item 0x%08x x %.1f -> %.1f (HorizSlide %.1f)", ids[i], *x, *x + dir[i] * extra, FIELD(it, ITEM_HSLIDE, float));
        *x += dir[i] * extra;
        done[ndone++] = ids[i];
    }
}
