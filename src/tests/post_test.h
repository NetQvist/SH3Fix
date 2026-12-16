/* [PostProcess] tests (post.c, softpart.c), part of unit.c: the passes on a real Windows Direct3D 9 device, checked by
   reading the picture back. The vertex program for the sprite tests is our own, written like the game's (vs_1_1, size and
   fog outputs, constants read through a0) and assembled with D3DX. With SH3FIX_PARTICLES_ACT=<path of a Particles.act>
   the game's own program is read from that file, translated and created as well. */
#define PW 512
#define PH 256
static IDirect3DDevice9 *pd;
static DWORD pimg[PH][PW];
static int pch(DWORD c, int s) { return (int)((c >> s) & 255); }
static int pg(int x, int y) { return pch(pimg[y][x], 8); }
static void p_read(void) {
    IDirect3DSurface9 *bb = NULL, *m = NULL;
    D3DLOCKED_RECT lr;
    memset(pimg, 0, sizeof pimg);
    IDirect3DDevice9_GetBackBuffer(pd, 0, 0, D3DBACKBUFFER_TYPE_MONO, &bb);
    IDirect3DDevice9_CreateOffscreenPlainSurface(pd, PW, PH, D3DFMT_A8R8G8B8, D3DPOOL_SYSTEMMEM, &m, NULL);
    CHECK(SUCCEEDED(IDirect3DDevice9_GetRenderTargetData(pd, bb, m)));
    if (SUCCEEDED(IDirect3DSurface9_LockRect(m, &lr, NULL, D3DLOCK_READONLY))) {
        for (int y = 0; y < PH; y++) memcpy(pimg[y], (BYTE *)lr.pBits + y * lr.Pitch, PW * 4);
        IDirect3DSurface9_UnlockRect(m);
    }
    IDirect3DSurface9_Release(m); IDirect3DSurface9_Release(bb);
}
static int p_open(void) {
    IDirect3D9 *d3d = Direct3DCreate9_sys();
    CHECK(d3d != NULL);
    if (!d3d) return 0;
    D3DPRESENT_PARAMETERS pp = {0};
    pp.Windowed = TRUE; pp.SwapEffect = D3DSWAPEFFECT_COPY; pp.BackBufferWidth = PW; pp.BackBufferHeight = PH;
    pp.BackBufferFormat = D3DFMT_A8R8G8B8; pp.hDeviceWindow = g_testWnd; pp.Flags = D3DPRESENTFLAG_LOCKABLE_BACKBUFFER;
    pp.EnableAutoDepthStencil = TRUE; pp.AutoDepthStencilFormat = D3DFMT_D24S8;
    HRESULT hr = IDirect3D9_CreateDevice(d3d, 0, D3DDEVTYPE_HAL, g_testWnd, D3DCREATE_HARDWARE_VERTEXPROCESSING, &pp, &pd);
    IDirect3D9_Release(d3d);
    CHECK(SUCCEEDED(hr));
    if (FAILED(hr)) { pd = NULL; return 0; }
    g_dev = pd;
    ws_refresh_bb(pd);
    post_device_ready(pd);
    IDirect3DDevice9_SetRenderState(pd, D3DRS_LIGHTING, 0);
    IDirect3DDevice9_SetRenderState(pd, D3DRS_CULLMODE, D3DCULL_NONE);
    return 1;
}
static void p_close(void) {
    post_device_gone();
    g_bbSurf = NULL; g_dev = NULL;
    CHECK_I(IDirect3DDevice9_Release(pd), 0);       /* nothing of ours still holds it */
    pd = NULL;
}
static void p_clear(DWORD c) { IDirect3DDevice9_Clear(pd, 0, NULL, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER | D3DCLEAR_STENCIL, c, 1, 0); }
typedef struct { float x, y, z; DWORD c; } PV;
static const D3DMATRIX k_id = {{{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1}}};
/* like the game's camera: near 0.1, far 1000 units, _34 = 1 */
static D3DMATRIX p_proj(void) {
    float n = 0.1f, f = 1000.0f;
    D3DMATRIX m = {{{1, 0, 0, 0, 0, 2, 0, 0, 0, 0, f / (f - n), 1, 0, 0, -n * f / (f - n), 0}}};
    return m;
}
static void p_quad(const PV v[4]) {
    IDirect3DDevice9_SetFVF(pd, D3DFVF_XYZ | D3DFVF_DIFFUSE);
    CHECK(SUCCEEDED(IDirect3DDevice9_DrawPrimitiveUP(pd, D3DPT_TRIANGLESTRIP, 2, v, sizeof(PV))));
}

TEST(t_post_view) {
    cfg.pp_aa = 1;
    if (!p_open()) return;
    D3DVIEWPORT9 vp = {32, 16, 400, 200, 0, 1}, got;
    for (int pass = 0; pass < 3; pass++) {           /* 0 = smoothing, 1 = sharpening, 2 = both */
        cfg.pp_aa = pass != 1; cfg.pp_sharpen = pass ? 1.0f : 0.0f;
        D3DVIEWPORT9 all = {0, 0, PW, PH, 0, 1};
        IDirect3DDevice9_SetViewport(pd, &all);
        p_clear(0xff404040);
        IDirect3DDevice9_BeginScene(pd);
        IDirect3DDevice9_SetTransform(pd, D3DTS_PROJECTION, &k_id);
        /* slightly slanted edge across the whole picture: steps about 8 pixels long */
        PV v[4] = {{-1, 0.10f, 0.5f, 0xffc0c0c0}, {1, -0.40f, 0.5f, 0xffc0c0c0}, {-1, -1, 0.5f, 0xffc0c0c0}, {1, -1, 0.5f, 0xffc0c0c0}};
        p_quad(v);
        p_read();
        static DWORD before[PH][PW];
        memcpy(before, pimg, sizeof before);
        IDirect3DDevice9_SetViewport(pd, &vp);
        IDirect3DDevice9_SetRenderState(pd, D3DRS_ALPHATESTENABLE, 1);
        IDirect3DDevice9_SetRenderState(pd, D3DRS_FOGENABLE, 1);
        IDirect3DSurface9 *ds0 = NULL, *ds1 = NULL, *rt = NULL;
        IDirect3DDevice9_GetDepthStencilSurface(pd, &ds0);
        CHECK_I(post_view(pd), 1);
        /* the device as it was */
        DWORD a = 0, f = 0, z = 0, fvf = 0;
        IDirect3DDevice9_GetRenderState(pd, D3DRS_ALPHATESTENABLE, &a); IDirect3DDevice9_GetRenderState(pd, D3DRS_FOGENABLE, &f);
        IDirect3DDevice9_GetRenderState(pd, D3DRS_ZENABLE, &z); IDirect3DDevice9_GetFVF(pd, &fvf);
        CHECK_I(a, 1); CHECK_I(f, 1); CHECK_I(z, 1); CHECK_I(fvf, D3DFVF_XYZ | D3DFVF_DIFFUSE);
        IDirect3DDevice9_GetViewport(pd, &got); CHECK(!memcmp(&got, &vp, sizeof vp));
        IDirect3DDevice9_GetDepthStencilSurface(pd, &ds1); CHECK(ds0 && ds0 == ds1);
        IDirect3DDevice9_GetRenderTarget(pd, 0, &rt); CHECK(rt == g_bbSurf);
        IDirect3DSurface9_Release(ds0); IDirect3DSurface9_Release(ds1); IDirect3DSurface9_Release(rt);
        CHECK_I(g_inRuntimePresent, 0);
        CHECK_I(IDirect3DDevice9_EndScene(pd), D3D_OK);      /* the game's scene is still open */
        IDirect3DDevice9_SetRenderState(pd, D3DRS_ALPHATESTENABLE, 0); IDirect3DDevice9_SetRenderState(pd, D3DRS_FOGENABLE, 0);
        p_read();
        int outside = 0, flat = 0, between = 0, over = 0;
        for (int y = 0; y < PH; y++) for (int x = 0; x < PW; x++) {
            int in = x >= 32 && x < 432 && y >= 16 && y < 216;
            if (!in) { outside += pimg[y][x] != before[y][x]; continue; }
            int g = pg(x, y), near_ = 0;
            for (int k = -3; k <= 3; k++) if (y + k >= 0 && y + k < PH && before[y + k][x] != before[y][x]) near_ = 1;
            if (!near_) flat += pimg[y][x] != before[y][x];
            between += g > 0x48 && g < 0xb8; over += g < 0x3c || g > 0xc4;
        }
        CHECK_I(outside, 0); CHECK_I(flat, 0);
        if (pass == 1) CHECK_I(between, 0); else CHECK(between > 200);   /* 400 columns: most steps are now ramps */
        if (pass == 0) CHECK_I(over, 0);
        if (g_verbose) printf("  pass %d: between %d, over %d\n", pass, between, over);
    }
    /* another render target: left alone */
    IDirect3DSurface9 *rt = NULL, *bb = NULL;
    IDirect3DDevice9_GetRenderTarget(pd, 0, &bb);
    IDirect3DDevice9_CreateRenderTarget(pd, PW, PH, D3DFMT_A8R8G8B8, D3DMULTISAMPLE_NONE, 0, 0, &rt, NULL);
    IDirect3DDevice9_SetRenderTarget(pd, 0, rt);
    CHECK_I(post_view(pd), 0);
    IDirect3DDevice9_SetRenderTarget(pd, 0, bb);
    IDirect3DSurface9_Release(rt); IDirect3DSurface9_Release(bb);
    p_close();
}

/* A floor and a wall on it, 1 unit = 10 m: shaded where they meet, nowhere else. */
TEST(t_post_ao) {
    cfg.pp_ao = 1.0f; cfg.pp_ao_radius = 5.0f;
    if (!p_open()) return;
    CHECK(g_poDepthTex != NULL);
    if (g_poDepthTex) {
        D3DMATRIX pr = p_proj();
        IDirect3DDevice9_SetTransform(pd, D3DTS_PROJECTION, &pr);
        p_clear(0xffc0c0c0);
        IDirect3DDevice9_BeginScene(pd);
        PV floor_[4] = {{-20, -1, 0.5f, 0xffc0c0c0}, {20, -1, 0.5f, 0xffc0c0c0}, {-20, -1, 40, 0xffc0c0c0}, {20, -1, 40, 0xffc0c0c0}};
        PV wall[4] = {{-2, 0.5f, 5, 0xffc0c0c0}, {2, 0.5f, 5, 0xffc0c0c0}, {-2, -1, 5, 0xffc0c0c0}, {2, -1, 5, 0xffc0c0c0}};
        p_quad(floor_); p_quad(wall);
        CHECK_I(post_ao(pd), 1);
        IDirect3DDevice9_EndScene(pd);
        p_read();
        /* foot of the wall: y = -1 at z = 5 -> ndc -0.4 -> row 179; wall top 0.5 -> ndc 0.2 -> row 102 */
        int foot = pg(256, 178), floorNear = pg(256, 181), mid = pg(256, 130), sky = pg(256, 20), open_ = pg(256, 245), side = pg(60, 200);
        if (g_verbose) printf("  foot %d, floor at the wall %d, wall middle %d, sky %d, open floor %d, side floor %d\n", foot, floorNear, mid, sky, open_, side);
        CHECK(foot < 0xb0); CHECK(floorNear < 0xb0); CHECK(foot > 0x40);
        CHECK(mid >= 0xbd); CHECK_I(sky, 0xc0); CHECK(open_ >= 0xbd); CHECK(side >= 0xbd);
        CHECK(pg(256, 98) >= 0xbd);                  /* the sky/floor just above the wall's top edge: no halo */
        int worst = 255;                             /* the whole open floor, to the horizon */
        for (int y = 130; y < 250; y++) for (int x = 8; x < 110; x++) if (pg(x, y) < worst) worst = pg(x, y);
        CHECK(worst >= 0xba);
        if (g_verbose) printf("  darkest open floor %d\n", worst);
    }
    p_close();
}

/* ---------- soft particles ---------- */
static const char k_ptText[] =
    "vs_1_1\n" "dcl_position v0\n" "dcl_color v1\n" "dcl_texcoord v2\n" "def c5, 0.0, 1.0, 0.5, 2.0\n"
    "mov a0.x, v2.x\n" "mov r5, c[a0.x+20]\n" "mul r5, r5, v1\n"
    "dp4 r0.x, v0, c0\n" "dp4 r0.y, v0, c1\n" "dp4 r0.z, v0, c2\n" "dp4 r0.w, v0, c3\n"
    "rcp r7.z, r0.w\n" "mul r7.x, c7.w, r7.z\n" "add r7.x, r7.x, c5.w\n" "sub r7.x, r7.x, c5.w\n" "max r6.x, r7.x, c5.y\n"
    "mov oPos, r0\n" "mad oFog, -r0.w, c7.x, c7.y\n" "mov oPts, r6.x\n" "mov oD0, r5\n";
typedef struct { const void *vt; } XBuf;                              /* ID3DXBuffer */
static void *xb_ptr(XBuf *b) { return ((void *(WINAPI *)(XBuf *))((void **)b->vt)[3])(b); }
static void xb_rel(XBuf *b) { ((ULONG (WINAPI *)(XBuf *))((void **)b->vt)[2])(b); }
static XBuf *p_assemble(const char *text, int len) {
    HMODULE x = LoadLibraryA("d3dx9_43.dll");
    HRESULT (WINAPI *as)(LPCSTR, UINT, const void *, void *, DWORD, XBuf **, XBuf **) =
        x ? (HRESULT (WINAPI *)(LPCSTR, UINT, const void *, void *, DWORD, XBuf **, XBuf **))GetProcAddress(x, "D3DXAssembleShader") : NULL;
    XBuf *code = NULL, *err = NULL;
    if (!as) return NULL;
    CHECK(SUCCEEDED(as(text, (UINT)len, NULL, NULL, 0, &code, &err)));
    if (code) xb_rel(code);
    if (err) xb_rel(err);
    code = err = NULL;
    if (FAILED(as(text, (UINT)len, NULL, NULL, 0, &code, &err))) { printf("  assembler: %s\n", err ? (char *)xb_ptr(err) : "?"); code = NULL; }
    if (err) xb_rel(err);
    return code;
}
typedef struct { float x, y, z; DWORD c; float u, v; } SV;

TEST(t_soft_particles) {
    float m[4];
    CHECK_I(soft_blend_mode(D3DBLEND_SRCALPHA, D3DBLEND_INVSRCALPHA, m), 1); CHECK_F(m[0], 1); CHECK_F(m[1], 0);
    CHECK_I(soft_blend_mode(D3DBLEND_ONE, D3DBLEND_ONE, m), 1); CHECK_F(m[0], 0); CHECK_F(m[1], 1);
    CHECK_I(soft_blend_mode(D3DBLEND_DESTCOLOR, D3DBLEND_ZERO, m), 1); CHECK_F(m[2], 1);
    CHECK_I(soft_blend_mode(D3DBLEND_DESTALPHA, D3DBLEND_ZERO, m), 0);
    DWORD out[512];
    CHECK_I(soft_translate(k_ptShader, out, 512), 0);                  /* doesn't write position and colour */
    cfg.pp_soft = 0.5f;
    XBuf *code = p_assemble(k_ptText, (int)strlen(k_ptText));
    if (!code) { printf("  t_soft_particles: no D3DX assembler, drawing not tested\n"); return; }
    CHECK_I(pt_is_particle_shader(xb_ptr(code)), 1);
    CHECK_I(soft_translate(xb_ptr(code), out, 40), 0);                 /* no room */
    if (!p_open()) { xb_rel(code); return; }
    IDirect3DVertexShader9 *vs = NULL;
    CHECK(SUCCEEDED(IDirect3DDevice9_CreateVertexShader(pd, xb_ptr(code), &vs)));
    soft_program_created(pd, xb_ptr(code), vs);
    CHECK_I(g_spCount, 1);
    SET_ORIG(o_SpDrawPrimitive, (*(void ***)pd)[81]);

    IDirect3DTexture9 *t = NULL;                                       /* left half bright, lower half more transparent */
    D3DLOCKED_RECT lr;
    IDirect3DDevice9_CreateTexture(pd, 16, 16, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &t, NULL);
    IDirect3DTexture9_LockRect(t, 0, &lr, NULL, 0);
    for (int y = 0; y < 16; y++) for (int x = 0; x < 16; x++)
        ((DWORD *)((BYTE *)lr.pBits + y * lr.Pitch))[x] = (y < 8 ? 0xe0000000u : 0x80000000u) | (x < 8 ? 0xffffffu : 0x80c0ffu);
    IDirect3DTexture9_UnlockRect(t, 0);
    IDirect3DVertexBuffer9 *vb = NULL;
    void *p;
    const SV sv = {0, 0, 10.0f, 0xffff8080, 1.4f, 0};                  /* a0 = floor(1.4) -> c21 */
    IDirect3DDevice9_CreateVertexBuffer(pd, sizeof sv, 0, D3DFVF_XYZ | D3DFVF_DIFFUSE | D3DFVF_TEX1, D3DPOOL_MANAGED, &vb, NULL);
    IDirect3DVertexBuffer9_Lock(vb, 0, 0, &p, 0); memcpy(p, &sv, sizeof sv); IDirect3DVertexBuffer9_Unlock(vb);

    D3DMATRIX pr = p_proj();
    static DWORD ref[PH][PW];
    /* left half of the sprite: a wall 0.05 units behind it; right half: nothing near */
    for (int blend = 0; blend < 2; blend++) {
        for (int soft = 0; soft < 2; soft++) {
            IDirect3DDevice9_SetTransform(pd, D3DTS_PROJECTION, &pr);
            IDirect3DDevice9_SetVertexShader(pd, NULL);
            IDirect3DDevice9_SetTexture(pd, 0, NULL);
            IDirect3DDevice9_SetRenderState(pd, D3DRS_ALPHABLENDENABLE, 0); IDirect3DDevice9_SetRenderState(pd, D3DRS_ZWRITEENABLE, 1);
            IDirect3DDevice9_SetRenderState(pd, D3DRS_FOGENABLE, 0);
            p_clear(0xff203040);
            IDirect3DDevice9_BeginScene(pd);
            PV wall[4] = {{-20, 20, 10.05f, 0xff203040}, {0, 20, 10.05f, 0xff203040}, {-20, -20, 10.05f, 0xff203040}, {0, -20, 10.05f, 0xff203040}};
            p_quad(wall);
            float c[44][4] = {{0}};
            c[0][0] = pr._11; c[1][1] = pr._22; c[2][2] = pr._33; c[2][3] = pr._43; c[3][2] = 1;
            c[7][0] = 0.03f; c[7][1] = 1.0f; c[7][3] = 1000.0f;          /* fog 0.7 at z 10; size 100 pixels */
            for (int k = 20; k < 24; k++) for (int j = 0; j < 4; j++) c[k][j] = k == 21 ? 0.9f : 0.2f;
            IDirect3DDevice9_SetVertexShaderConstantF(pd, 0, &c[0][0], 44);
            IDirect3DDevice9_SetVertexShader(pd, vs);
            IDirect3DDevice9_SetFVF(pd, D3DFVF_XYZ | D3DFVF_DIFFUSE | D3DFVF_TEX1);
            IDirect3DDevice9_SetStreamSource(pd, 0, vb, 0, sizeof sv);
            IDirect3DDevice9_SetTexture(pd, 0, (IDirect3DBaseTexture9 *)t);
            static const DWORD rs[][2] = {{D3DRS_POINTSPRITEENABLE, 1}, {D3DRS_ALPHABLENDENABLE, 1}, {D3DRS_ZWRITEENABLE, 0},
                                          {D3DRS_FOGENABLE, 1}, {D3DRS_FOGCOLOR, 0xff6080a0}};
            for (int k = 0; k < 5; k++) IDirect3DDevice9_SetRenderState(pd, (D3DRENDERSTATETYPE)rs[k][0], rs[k][1]);
            float mx = 256; DWORD mxd; memcpy(&mxd, &mx, 4);
            IDirect3DDevice9_SetRenderState(pd, D3DRS_POINTSIZE_MAX, mxd);
            IDirect3DDevice9_SetRenderState(pd, D3DRS_SRCBLEND, blend ? D3DBLEND_ONE : D3DBLEND_SRCALPHA);
            IDirect3DDevice9_SetRenderState(pd, D3DRS_DESTBLEND, blend ? D3DBLEND_ONE : D3DBLEND_INVSRCALPHA);
            IDirect3DDevice9_SetTextureStageState(pd, 0, D3DTSS_COLOROP, D3DTOP_MODULATE);
            IDirect3DDevice9_SetTextureStageState(pd, 0, D3DTSS_ALPHAOP, D3DTOP_MODULATE);
            /* as the game sets them (GWX log, 2026-12-16): alpha 4(34,1) and 4(34,33) */
            IDirect3DDevice9_SetTextureStageState(pd, 0, D3DTSS_ALPHAARG1, D3DTA_TEXTURE | D3DTA_ALPHAREPLICATE);
            IDirect3DDevice9_SetTextureStageState(pd, 0, D3DTSS_ALPHAARG2, blend ? D3DTA_CURRENT | D3DTA_ALPHAREPLICATE : D3DTA_CURRENT);
            unsigned was = g_spDraws;
            HRESULT hr = soft ? h_SpDrawPrimitive(pd, D3DPT_POINTLIST, 0, 1) : IDirect3DDevice9_DrawPrimitive(pd, D3DPT_POINTLIST, 0, 1);
            CHECK(SUCCEEDED(hr)); CHECK_I(g_spDraws - was, soft);
            IDirect3DVertexShader9 *now = NULL; IDirect3DPixelShader9 *ps = NULL;
            IDirect3DDevice9_GetVertexShader(pd, &now); CHECK(now == vs); if (now) IDirect3DVertexShader9_Release(now);
            IDirect3DDevice9_GetPixelShader(pd, &ps); CHECK(ps == NULL);
            IDirect3DDevice9_EndScene(pd);
            p_read();
            if (!soft) memcpy(ref, pimg, sizeof ref);
        }
        int worst = 0, drawn = 0, faded = 0, left = 0;
        for (int y = 0; y < PH; y++) for (int x = 0; x < PW; x++) {
            int far_ = x >= 256, was = ref[y][x] != ref[0][0];
            for (int s = 0; s < 24; s += 8) {
                int dif = abs(pch(ref[y][x], s) - pch(pimg[y][x], s));
                if (far_ && dif > worst) worst = dif;
            }
            drawn += was && far_; left += was && !far_;
            faded += was && !far_ && abs(pg(x, y) - pch(ref[0][0], 8)) < abs(pch(ref[y][x], 8) - pch(ref[0][0], 8)) / 4;
        }
        if (g_verbose) printf("  blend %d: far half %d pixels, worst difference %d; near half %d, faded %d\n", blend, drawn, worst, left, faded);
        CHECK(drawn > 4500 && drawn < 5500);                           /* 100x100 sprite */
        CHECK(worst <= 2);                                             /* same size, colour, texture and fog as the game's */
        CHECK(left > 4500 && faded > left * 9 / 10);
    }
    /* a state ps_soft doesn't reproduce: the game's own draw */
    unsigned was = g_spDraws, kept = g_spLeft;
    IDirect3DDevice9_SetRenderState(pd, D3DRS_ZWRITEENABLE, 1);
    IDirect3DDevice9_BeginScene(pd);
    h_SpDrawPrimitive(pd, D3DPT_POINTLIST, 0, 1);
    IDirect3DDevice9_EndScene(pd);
    CHECK_I(g_spDraws - was, 0); CHECK_I(g_spLeft - kept, 1);

    char path[MAX_PATH];
    if (GetEnvironmentVariableA("SH3FIX_PARTICLES_ACT", path, sizeof path)) {
        FILE *f = fopen(path, "rb");
        static char act[1 << 20];
        int n = f ? (int)fread(act, 1, sizeof act - 1, f) : 0, at = 0;
        if (f) fclose(f);
        while (at < n - 6 && memcmp(act + at, "vs.1.1", 6)) at++;
        CHECK(at < n - 6);
        if (at < n - 6) {
            XBuf *game = p_assemble(act + at, (int)strlen(act + at));
            CHECK(game != NULL);
            IDirect3DVertexShader9 *gvs = NULL;
            if (game) {
                int k = soft_translate(xb_ptr(game), out, 512);
                CHECK(k > 0);
                CHECK(k > 0 && SUCCEEDED(IDirect3DDevice9_CreateVertexShader(pd, out, &gvs)));
                printf("  the game's particle program: translated to %d tokens\n", k);
                if (gvs) IDirect3DVertexShader9_Release(gvs);
                xb_rel(game);
            }
        }
    }
    IDirect3DDevice9_SetVertexShader(pd, NULL); IDirect3DDevice9_SetStreamSource(pd, 0, NULL, 0, 0); IDirect3DDevice9_SetTexture(pd, 0, NULL);
    IDirect3DVertexBuffer9_Release(vb); IDirect3DTexture9_Release(t); IDirect3DVertexShader9_Release(vs);
    xb_rel(code);
    p_close();
}
