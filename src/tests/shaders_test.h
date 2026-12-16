/* [Shaders] tests (shaders.c), part of unit.c: shaders of our own, written like the game's (model 1.1), are created
   through the hooks on a real Windows Direct3D 9 device with replacement files in the current (scratch) folder. */
static void s_write(const char *name, const void *data, size_t n) {
    char p[MAX_PATH];
    snprintf(p, sizeof p, "%s\\%s", cfg.cs_folder, name);
    FILE *f = fopen(p, "wb");
    CHECK(f != NULL);
    if (f) { fwrite(data, 1, n, f); fclose(f); }
}
static void s_text(const char *base, const char *ext, const char *text) {
    char n[64];
    snprintf(n, sizeof n, "%s.%s", base, ext);
    s_write(n, text, strlen(text));
}
static void s_delete(const char *base, const char *ext) {
    char p[MAX_PATH];
    snprintf(p, sizeof p, "%s\\%s.%s", cfg.cs_folder, base, ext);
    CHECK(DeleteFileA(p));
}
static void s_forget(void) {                          /* as after a restart of the game */
    for (int i = 0; i < g_csCount; i++) { free(g_cs[i].code); g_cs[i].code = NULL; }
    g_csCount = g_csReplaced = 0;
}
/* The colour a quad gets: ps/vs created through the hooks, constants as the "game" sets them. */
static DWORD s_draw(const DWORD *vsCode, const DWORD *psCode) {
    IDirect3DVertexShader9 *vs = NULL;
    IDirect3DPixelShader9 *ps = NULL;
    static const float c0[4] = {0, 1, 0, 1};
    const PV v[4] = {{-1, 1, 0.5f, 0xff0000ff}, {1, 1, 0.5f, 0xff0000ff}, {-1, -1, 0.5f, 0xff0000ff}, {1, -1, 0.5f, 0xff0000ff}};
    if (vsCode) CHECK(SUCCEEDED(h_CreateVertexShader(pd, vsCode, &vs)));
    if (psCode) CHECK(SUCCEEDED(h_CreatePixelShader(pd, psCode, &ps)));
    p_clear(0xff101010);
    IDirect3DDevice9_BeginScene(pd);
    IDirect3DDevice9_SetTransform(pd, D3DTS_PROJECTION, &k_id);
    IDirect3DDevice9_SetFVF(pd, D3DFVF_XYZ | D3DFVF_DIFFUSE);
    IDirect3DDevice9_SetVertexShader(pd, vs);
    IDirect3DDevice9_SetPixelShader(pd, ps);
    IDirect3DDevice9_SetPixelShaderConstantF(pd, 0, c0, 1);
    CHECK(SUCCEEDED(IDirect3DDevice9_DrawPrimitiveUP(pd, D3DPT_TRIANGLESTRIP, 2, v, sizeof(PV))));
    IDirect3DDevice9_SetVertexShader(pd, NULL); IDirect3DDevice9_SetPixelShader(pd, NULL);
    IDirect3DDevice9_EndScene(pd);
    p_read();
    if (vs) IDirect3DVertexShader9_Release(vs);
    if (ps) IDirect3DPixelShader9_Release(ps);
    return pimg[PH / 2][PW / 2] & 0xffffffu;
}

TEST(t_custom_shaders) {
    static const char vsText[] = "vs_1_1\n" "dcl_position v0\n" "dcl_color v1\n" "def c9, 1.0, 0.0, 0.5, 2.0\n" "mov oPos, v0\n" "mov oD0, v1\n";
    static const char psText[] = "ps_1_1\n" "def c1, 0.0, 0.0, 0.0, 1.0\n" "mov r0, v0\n";                 /* vertex colour: blue */
    static const char psRed[] = "// our own\nfloat4 main() : COLOR { return float4(1, 0, 0, 1); }\n";
    static const char psConst[] = "// target: ps_2_b\nfloat4 tint : register(c0);\nfloat4 main(float4 c : COLOR0) : COLOR { return tint + c; }\n";
    static const char vsGrey[] = "#include \"common.h\"\nvoid main(float4 p : POSITION, out float4 o : POSITION, out float4 c : COLOR0) { o = p; c = GREY; }\n";
    /* scanning and hashing */
    static const DWORD a[] = {0xffff0101, 81, 0xa00f0001, 0x0000ffff, 0, 0, 0, 1, 0x800f0000, 0x90e40000, 0x0000ffff};
    static const DWORD b[] = {0xffff0101, 0x0002fffe, 0x0000ffff, 7, 81, 0xa00f0001, 0x0000ffff, 0, 0, 0, 1, 0x800f0000, 0x90e40000, 0x0000ffff};
    DWORD c[11];
    CHECK_I(cs_tokens(a, 1, 64), 11); CHECK_I(cs_tokens(b, 1, 64), 14);       /* def values and comments aren't the end */
    CHECK_I(cs_tokens(a, 0, 64), 0); CHECK_I(cs_tokens(a, 1, 10), 0); CHECK_I(cs_tokens(NULL, 1, 64), 0);
    CHECK(cs_hash(a, 11) == cs_hash(b, 14));                                   /* comments don't count */
    memcpy(c, a, sizeof c); c[4] = 1;
    CHECK(cs_hash(a, 11) != cs_hash(c, 11));
    char t[16];
    cs_target("x", 0, t); CHECK(!strcmp(t, "vs_2_0")); cs_target("\n//x\n// target:  ps_2_a\r\n", 1, t); CHECK(!strcmp(t, "ps_2_a"));

    CHECK_I(cs_load_compiler(), 1);
    CHECK(g_csCompile && g_csAssemble && g_csDisasm);
    if (!g_csAssemble) return;
    CsBlob *vb = NULL, *pb = NULL;
    CHECK(SUCCEEDED(g_csAssemble(vsText, strlen(vsText), NULL, NULL, NULL, 0, &vb, NULL)));
    CHECK(SUCCEEDED(g_csAssemble(psText, strlen(psText), NULL, NULL, NULL, 0, &pb, NULL)));
    if (!vb || !pb || !p_open()) return;
    const DWORD *vs = vb->vt->GetBufferPointer(vb), *ps = pb->vt->GetBufferPointer(pb);
    SET_ORIG(o_CreateVertexShader, (*(void ***)pd)[91]);
    SET_ORIG(o_CreatePixelShader, (*(void ***)pd)[106]);
    GetCurrentDirectoryA(MAX_PATH - 32, cfg.cs_folder);
    lstrcatA(cfg.cs_folder, "\\cs_test");
    char vn[32], pn[32], path[MAX_PATH + 64];
    cs_name(cs_hash(vs, cs_tokens(vs, 0, 999)), 0, vn); cs_name(cs_hash(ps, cs_tokens(ps, 1, 999)), 1, pn);

    /* off, and the dump: readable, and assembled again it is the same shader */
    CHECK_I(s_draw(vs, ps), 0x0000ff); CHECK_I(g_csCount, 1);                  /* (the vertex hook asks only when on) */
    s_forget();
    cfg.cs_dump = 1;
    CHECK_I(s_draw(vs, ps), 0x0000ff); CHECK_I(g_csCount, 2); CHECK_I(g_csReplaced, 0);
    for (int i = 0; i < 2; i++) {
        DWORD n = 0;
        snprintf(path, sizeof path, "%s\\dump\\%s.asm", cfg.cs_folder, i ? pn : vn);
        char *text = cs_read(path, &n);
        CsBlob *again = NULL;
        CHECK(text != NULL);
        if (!text) continue;
        if (g_verbose) printf("  %s\n%s\n", path, text);
        CHECK(SUCCEEDED(g_csAssemble(text, n, NULL, NULL, NULL, 0, &again, NULL)));
        if (again) {
            const DWORD *q = again->vt->GetBufferPointer(again), *orig = i ? ps : vs;
            CHECK(cs_hash(q, cs_tokens(q, i, 999)) == cs_hash(orig, cs_tokens(orig, i, 999)));
            cs_release(again);
        }
        free(text); DeleteFileA(path);
    }
    cfg.cs_dump = 0; cfg.cs_custom = 1;

    /* HLSL; read once per run */
    s_forget(); s_text(pn, "hlsl", psRed);
    CHECK_I(s_draw(NULL, ps), 0xff0000); CHECK_I(g_csReplaced, 1);
    s_text(pn, "hlsl", psConst);
    CHECK_I(s_draw(NULL, ps), 0xff0000);
    s_forget();
    CHECK_I(s_draw(vs, ps), 0x00ffff);                                         /* the game's constant and vertex colour */
    /* a vertex shader with an include */
    s_write("common.h", "#define GREY float4(0.2, 0.2, 0.2, 1)\n", 38); s_text(vn, "hlsl", vsGrey);
    s_delete(pn, "hlsl"); s_forget();
    CHECK_I(s_draw(vs, ps), 0x333333);
    s_delete(vn, "hlsl"); s_delete("common", "h");
    /* assembly */
    s_forget(); s_text(pn, "asm", "ps_1_1\ndef c2, 1.0, 1.0, 0.0, 1.0\nmov r0, c2\n");
    CHECK_I(s_draw(NULL, ps), 0xffff00);
    /* a broken .hlsl: the game's shader, not the .asm beside it */
    s_forget(); s_text(pn, "hlsl", "float4 main() : COLOR { return nonsense; }\n");
    CHECK_I(s_draw(NULL, ps), 0x0000ff); CHECK_I(g_csReplaced, 0);
    s_delete(pn, "hlsl"); s_delete(pn, "asm");
    /* compiled files: right, of the other kind, cut off */
    static const DWORD green[] = {0xffff0101, 81, 0xa00f0002, 0, 0x3f800000, 0, 0x3f800000, 1, 0x800f0000, 0xa0e40002, 0x0000ffff};
    s_forget(); s_write(strcat(strcpy(path, pn), ".cso"), green, sizeof green);
    CHECK_I(s_draw(NULL, ps), 0x00ff00);
    s_forget(); s_write(path, vs, (size_t)cs_tokens(vs, 0, 999) * 4);
    CHECK_I(s_draw(NULL, ps), 0x0000ff);
    s_forget(); s_write(path, green, sizeof green - 4);
    CHECK_I(s_draw(NULL, ps), 0x0000ff);
    /* bytecode the runtime refuses (an unknown instruction): the game's */
    DWORD bad[11];
    memcpy(bad, green, sizeof bad); bad[7] = 0x3f;
    s_forget(); s_write(path, bad, sizeof bad);
    CHECK_I(s_draw(NULL, ps), 0x0000ff); CHECK_I(g_csReplaced, 0);
    /* SH3Fix's own shaders never come from a file */
    s_forget(); s_write(path, green, sizeof green);
    IDirect3DPixelShader9 *own = NULL;
    CHECK(SUCCEEDED(shaders_create_own_ps(pd, ps, &own))); CHECK_I(g_csCount, 0);
    if (own) IDirect3DPixelShader9_Release(own);
    s_delete(pn, "cso");
    snprintf(path, sizeof path, "%s\\dump", cfg.cs_folder);
    CHECK(RemoveDirectoryA(path)); CHECK(RemoveDirectoryA(cfg.cs_folder));
    s_forget();
    SET_ORIG(o_CreateVertexShader, NULL); SET_ORIG(o_CreatePixelShader, NULL);
    cs_release(vb); cs_release(pb);
    p_close();
}

/* The sun's registers: the game's light direction is the active camera's view of it. */
TEST(t_shader_sun) {
    if (!p_open()) return;
    SET_ORIG(o_SetLight, (*(void ***)pd)[51]);
    const float up = 0.6f, fwd = 0.8f, none[4] = {0};                          /* the sun: 37 degrees up, along world z */
    float got[8];
    void *cam = cam_new();
    D3DLIGHT9 l;
    memset(&l, 0, sizeof l);
    l.Type = D3DLIGHT_DIRECTIONAL; l.Diffuse.r = 1.0f; l.Diffuse.g = 0.8f; l.Diffuse.b = 0.5f; l.Range = 1000;
    l.Direction.x = 0; l.Direction.y = -up; l.Direction.z = -fwd;
    g_csCamKnown = 0; g_csReflect = -1.0f; g_csSunLogs = 0;
    IDirect3DDevice9_SetPixelShaderConstantF(pd, 20, none, 1);
    cfg.cs_custom = 1;
    CHECK(SUCCEEDED(h_SetLight(pd, 0, &l)));                                   /* no camera yet: not used, but passed on */
    IDirect3DDevice9_GetPixelShaderConstantF(pd, 20, got, 1); CHECK_F(got[3], 0);
    D3DLIGHT9 back; IDirect3DDevice9_GetLight(pd, 0, &back); CHECK_F(back.Direction.y, -up);
    for (int turn = 0; turn < 8; turn++) {                                     /* the camera looks around: the sun stays */
        float a = turn * 0.8f, t = turn * 0.2f - 0.7f, ca = cosf(a), sa = sinf(a), ct = cosf(t), st = sinf(t);
        float ax[3][3] = {{ca, 0, -sa}, {sa * st, ct, ca * st}, {sa * ct, -st, ca * ct}};   /* right, up, forward */
        for (int c = 0; c < 3; c++) for (int r = 0; r < 3; r++) cam_setf(cam, 0x6c + 4 * (r * 3 + c), ax[c][r]);
        shaders_camera(cam);
        float *d = &l.Direction.x;
        for (int c = 0; c < 3; c++) d[c] = -(ax[c][1] * up + ax[c][2] * fwd);
        h_SetLight(pd, 0, &l);
        IDirect3DDevice9_GetPixelShaderConstantF(pd, 20, got, 2);
        CHECK(fabsf(got[0]) < 0.001f && fabsf(got[1] - up) < 0.001f && fabsf(got[2] - fwd) < 0.001f); CHECK_F(got[3], 1);
        CHECK_F(got[4], 1.0f); CHECK_F(got[5], 0.8f); CHECK_F(got[6], 0.5f);
    }
    /* the light off the water comes from below: it isn't the sun, but dims the glitter */
    static const float id[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
    for (int i = 0; i < 9; i++) cam_setf(cam, 0x6c + 4 * i, id[i]);
    shaders_camera(cam);
    l.Direction.x = 0; l.Direction.y = 1.43f; l.Direction.z = 1; l.Diffuse.r = l.Diffuse.g = l.Diffuse.b = 0.11f;
    h_SetLight(pd, 1, &l);
    IDirect3DDevice9_GetPixelShaderConstantF(pd, 20, got, 2); CHECK_F(got[4], 1.0f);
    l.Direction.y = -up; l.Direction.z = -fwd; l.Diffuse.r = 1.0f;
    h_SetLight(pd, 0, &l);
    IDirect3DDevice9_GetPixelShaderConstantF(pd, 20, got, 2); CHECK_F(got[4], 0.5f);
    l.Type = D3DLIGHT_POINT; l.Diffuse.r = 0.2f;                               /* lamps and explosions */
    h_SetLight(pd, 2, &l);
    IDirect3DDevice9_GetPixelShaderConstantF(pd, 20, got, 2); CHECK_F(got[4], 0.5f);
    /* a low sun: both lights are dimmer, the weather is the same */
    l.Type = D3DLIGHT_DIRECTIONAL; l.Diffuse.r = 0.45f; l.Diffuse.g = l.Diffuse.b = 0.1f; g_csReflect = 0.117f;
    h_SetLight(pd, 0, &l);
    IDirect3DDevice9_GetPixelShaderConstantF(pd, 20, got, 2); CHECK_F(got[4], 0.45f);
    free(cam);
    g_csCamKnown = 0; g_csReflect = -1.0f;
    SET_ORIG(o_SetLight, NULL);
    p_close();
}

/* shaders\water in this repository: every file compiles and the device takes it. */
TEST(t_water_shaders) {
    static const char *const name[4] = {"vs_455e292fe85e4814", "vs_ba06a659fe9441ec", "ps_b814f074a515ce06", "ps_63fff76edc451d30"};
    if (!p_open()) return;
    for (int i = 0; i < 4; i++) {
        char path[MAX_PATH + 64];
        const char *end = strrchr(__FILE__, '\\'), *slash = strrchr(__FILE__, '/');
        if (slash > end) end = slash;
        int there = 0, pixel = name[i][0] == 'p';
        snprintf(path, sizeof path, "%.*s\\..\\..\\shaders\\water\\%s.hlsl", (int)(end - __FILE__), __FILE__, name[i]);
        DWORD *code = cs_build(path, "hlsl", pixel, &there);
        CHECK(there); CHECK(code != NULL);
        if (!code) continue;
        IUnknown *s = NULL;
        CHECK(SUCCEEDED(pixel ? IDirect3DDevice9_CreatePixelShader(pd, code, (IDirect3DPixelShader9 **)&s)
                              : IDirect3DDevice9_CreateVertexShader(pd, code, (IDirect3DVertexShader9 **)&s)));
        if (s) s->lpVtbl->Release(s);
        free(code);
    }
    p_close();
}
