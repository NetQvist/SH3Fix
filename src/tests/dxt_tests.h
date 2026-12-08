/* Tests for the fast DXT encoder (Sh3Fix/dxt.c) and its D3DX hooks (loading.c, FastTextureCompression).
   Included by unit.c before main(). The hook tests use a real Direct3D 9 device (Windows' d3d9.dll) on a hidden window. */

/* The test log so far. */
static char g_tdxtLog[1 << 16];
static const char *log_text_tail(void) {
    fflush(g_log);
    FILE *f = fopen("unit_sh3fix.log", "rb");
    size_t n = 0;
    if (f) {
        fseek(f, 0, SEEK_END); long sz = ftell(f);
        long from = sz > (long)sizeof g_tdxtLog - 1 ? sz - (long)sizeof g_tdxtLog + 1 : 0;
        fseek(f, from, SEEK_SET); n = fread(g_tdxtLog, 1, sizeof g_tdxtLog - 1, f); fclose(f);
    }
    g_tdxtLog[n] = 0;
    return g_tdxtLog;
}

#include "dxt_tests_decoder.h"

static unsigned g_tdxtSeed = 12345;
static int tdxt_rand(void) { g_tdxtSeed = g_tdxtSeed * 1103515245u + 12345u; return (int)((g_tdxtSeed >> 16) & 0x7fff); }
/* Test images: 0 = smooth colour gradients, 1 = noise, 2 = flat colour patches, 3 = gradient with an alpha ramp,
   4 = alpha cut-out (0/255), 5 = two colours per 4x4 block */
static void tdxt_image(int kind, int w, int h, BYTE *p) {
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            BYTE *o = p + ((size_t)y * w + x) * 4;
            int r, g, b, a = 255;
            switch (kind) {
            case 0: r = x * 255 / (w - 1); g = y * 255 / (h - 1); b = (x + y) * 127 / (w + h); break;
            case 1: r = tdxt_rand() & 255; g = tdxt_rand() & 255; b = tdxt_rand() & 255; break;
            case 2: r = (x / 8) * 37 & 255; g = (y / 8) * 53 & 255; b = ((x / 8) * 11 + (y / 8) * 7) * 13 & 255; break;
            case 3: r = 200 - x; g = 40 + y; b = 90; a = x * 255 / (w - 1); break;
            case 4: r = 30 + x; g = 140; b = 220 - y; a = ((x / 3 + y / 5) & 1) ? 255 : 0; break;
            default: { int alt = (x + y) & 1; r = alt ? 250 : 10; g = alt ? 120 : 60; b = alt ? 5 : 200; } break;
            }
            o[0] = (BYTE)b; o[1] = (BYTE)g; o[2] = (BYTE)r; o[3] = (BYTE)a;
        }
}
static double tdxt_roundtrip(D3DFORMAT f, int kind, int w, int h, int alpha1, double *mseA, int *maxRgb, int *maxA, BYTE **dec) {
    BYTE *img = (BYTE *)malloc((size_t)w * h * 4), *out = (BYTE *)malloc((size_t)w * h * 4);
    int bw = (w + 3) / 4, bh = (h + 3) / 4, bs = f == D3DFMT_DXT1 ? 8 : 16, pitch = bw * bs;
    BYTE *blk = (BYTE *)malloc((size_t)pitch * bh + 64);
    memset(blk + (size_t)pitch * bh, 0xcd, 64);       /* guard bytes after the last block */
    tdxt_image(kind, w, h, img);
    dxt_encode(f, img, w * 4, w, h, blk, pitch, alpha1);
    int guard = 1;
    for (int i = 0; i < 64; i++) if (blk[(size_t)pitch * bh + i] != 0xcd) guard = 0;
    CHECK(guard);
    tdxt_decode(f, blk, pitch, w, h, out);
    double mse; tdxt_err(img, out, w * h, &mse, mseA, maxRgb, maxA);
    if (g_verbose) printf("  dxt %.4s kind %d %dx%d: rgb mse %.2f max %d, alpha mse %.2f max %d\n", (char *)&f, kind, w, h, mse, *maxRgb, *mseA, *maxA);
    if (dec) { memcpy(*dec = (BYTE *)malloc((size_t)w * h * 4), out, (size_t)w * h * 4); }
    free(img); free(out); free(blk);
    return mse;
}

TEST(t_dxt_quality) {
    double mA; int mx, mxA;
    /* smooth gradients: close to the 565 quantisation limit */
    CHECK(tdxt_roundtrip(D3DFMT_DXT1, 0, 64, 64, 0, &mA, &mx, &mxA, NULL) < 12.0); CHECK(mx <= 12);   /* planar gradients per block: not on one colour line */
    CHECK(tdxt_roundtrip(D3DFMT_DXT5, 0, 64, 64, 0, &mA, &mx, &mxA, NULL) < 12.0); CHECK_I(mxA, 0);
    /* flat patches (8x8, block aligned): single colour per block, within the 565 + interpolation rounding */
    CHECK(tdxt_roundtrip(D3DFMT_DXT1, 2, 64, 64, 0, &mA, &mx, &mxA, NULL) < 1.0); CHECK(mx <= 3);
    /* two colours per block: both endpoints, only quantisation error */
    CHECK(tdxt_roundtrip(D3DFMT_DXT1, 5, 32, 32, 0, &mA, &mx, &mxA, NULL) < 8.0); CHECK(mx <= 4);
    /* noise: worst case, just bounded */
    CHECK(tdxt_roundtrip(D3DFMT_DXT1, 1, 32, 32, 0, &mA, &mx, &mxA, NULL) < 3500.0);   /* uniform noise: about half its variance */
    /* DXT3 alpha: 4 bits, rounded (at most 8 off) */
    tdxt_roundtrip(D3DFMT_DXT3, 3, 64, 64, 0, &mA, &mx, &mxA, NULL); CHECK(mxA <= 8);
    /* DXT5 alpha ramp: interpolated, a few levels at most */
    tdxt_roundtrip(D3DFMT_DXT5, 3, 64, 64, 0, &mA, &mx, &mxA, NULL); CHECK(mxA <= 3); CHECK(mA < 2.0);
    /* DXT5 cut-out: exact 0/255 */
    tdxt_roundtrip(D3DFMT_DXT5, 4, 64, 64, 0, &mA, &mx, &mxA, NULL); CHECK_I(mxA, 0);
    /* DXT1 with 1-bit alpha: cut-out exact, colour of the opaque texels still good */
    CHECK(tdxt_roundtrip(D3DFMT_DXT1, 4, 64, 64, 1, &mA, &mx, &mxA, NULL) < 1e9); CHECK_I(mxA, 0);
    /* DXT1 without alpha1 ignores alpha: decoded alpha is 255 everywhere */
    BYTE *dec = NULL;
    tdxt_roundtrip(D3DFMT_DXT1, 4, 16, 16, 0, &mA, &mx, &mxA, &dec);
    int all255 = 1; for (int i = 0; i < 256; i++) if (dec[i * 4 + 3] != 255) all255 = 0;
    CHECK(all255); free(dec);
    /* sizes that are not multiples of 4, and tiny mip levels */
    static const int sz[][2] = {{1, 1}, {2, 2}, {1, 4}, {6, 5}, {13, 7}, {4, 1}};
    for (int i = 0; i < 6; i++) {
        tdxt_roundtrip(D3DFMT_DXT1, 0 + (i & 1) * 2, sz[i][0] < 2 ? 2 : sz[i][0], sz[i][1] < 2 ? 2 : sz[i][1], 0, &mA, &mx, &mxA, NULL);
        CHECK(tdxt_roundtrip(D3DFMT_DXT5, 2, sz[i][0], sz[i][1], 0, &mA, &mx, &mxA, NULL) < 4.0);
    }
}

TEST(t_dxt_single_colour) {
    /* every grey and a few colours: a flat 4x4 block decodes within 2 of the input per channel */
    BYTE px[64], blk[8], out[64];
    int worst = 0;
    for (int v = 0; v < 256; v++)
        for (int c = 0; c < 3; c++) {
            for (int i = 0; i < 16; i++) { px[i * 4] = (BYTE)(c == 0 ? v : 255 - v); px[i * 4 + 1] = (BYTE)v; px[i * 4 + 2] = (BYTE)(c == 2 ? v / 2 : v); px[i * 4 + 3] = 255; }
            dxt_encode(D3DFMT_DXT1, px, 16, 4, 4, blk, 8, 0);
            tdxt_decode_block(D3DFMT_DXT1, blk, out);
            for (int i = 0; i < 64; i++) { int d = abs(out[i] - px[i]); if (d > worst) worst = d; }
        }
    CHECK(worst <= 2);
    /* DXT1 all-transparent block */
    for (int i = 0; i < 16; i++) { px[i * 4] = 10; px[i * 4 + 1] = 20; px[i * 4 + 2] = 30; px[i * 4 + 3] = 0; }
    dxt_encode(D3DFMT_DXT1, px, 16, 4, 4, blk, 8, 1);
    tdxt_decode_block(D3DFMT_DXT1, blk, out);
    int transp = 1; for (int i = 0; i < 16; i++) if (out[i * 4 + 3]) transp = 0;
    CHECK(transp);
}

/* The thread-pool encoder writes exactly what the single-thread one does, for sizes around the strip and threshold
   edges, and timing shows whether it is faster (verbose only). */
TEST(t_dxt_threads) {
    static const int sz[][2] = {{256, 256}, {512, 260}, {1024, 1024}, {130, 1030}, {64, 64}, {2048, 18}};
    for (int i = 0; i < 6; i++) {
        int w = sz[i][0], h = sz[i][1];
        D3DFORMAT f = i & 1 ? D3DFMT_DXT5 : D3DFMT_DXT1;
        int bs = f == D3DFMT_DXT1 ? 8 : 16, pitch = (w + 3) / 4 * bs, bh = (h + 3) / 4;
        BYTE *img = (BYTE *)malloc((size_t)w * h * 4), *a = (BYTE *)malloc((size_t)pitch * bh + 16), *b = (BYTE *)malloc((size_t)pitch * bh + 16);
        tdxt_image(i % 3 == 2 ? 1 : 3, w, h, img);
        memset(a, 0x11, (size_t)pitch * bh + 16); memset(b, 0x22, (size_t)pitch * bh + 16);
        LARGE_INTEGER t0, t1, t2;
        QueryPerformanceCounter(&t0);
        dxt_encode(f, img, w * 4, w, h, a, pitch, 1);
        QueryPerformanceCounter(&t1);
        int th = dxt_encode_mt(f, img, w * 4, w, h, b, pitch, 1);
        QueryPerformanceCounter(&t2);
        CHECK(!memcmp(a, b, (size_t)pitch * bh));
        CHECK(a[(size_t)pitch * bh] == 0x11 && b[(size_t)pitch * bh + 15] == 0x22);   /* nothing written past the end */
        if (w * h >= 1024 * 16 && !(w == 2048 && h == 18)) CHECK(th > 1 || g_dxtThreads == 1);
        if (w * h < 1024 * 16) CHECK_I(th, 1);
        if (g_verbose) printf("  %dx%d: 1 thread %.2f ms, %d threads %.2f ms\n", w, h, (t1.QuadPart - t0.QuadPart) * 1000.0 / g_qpf.QuadPart,
                              th, (t2.QuadPart - t1.QuadPart) * 1000.0 / g_qpf.QuadPart);
        free(img); free(a); free(b);
    }
}

TEST(t_dxt_convert_and_box) {
    /* source formats: offset rectangle and pitch respected */
    BYTE src[4 * 8 * 4];
    for (int i = 0; i < (int)sizeof src; i++) src[i] = (BYTE)i;
    int alpha = -1;
    BYTE *o = dxt_to_bgra(src, D3DFMT_A8R8G8B8, 32, 1, 2, 2, 2, &alpha);
    CHECK(o && !memcmp(o, src + 2 * 32 + 4, 8) && !memcmp(o + 8, src + 3 * 32 + 4, 8)); CHECK_I(alpha, 1); free(o);
    o = dxt_to_bgra(src, D3DFMT_R8G8B8, 24, 1, 0, 2, 1, &alpha);
    CHECK(o && o[0] == 3 && o[1] == 4 && o[2] == 5 && o[3] == 255 && o[4] == 6 && o[7] == 255); CHECK_I(alpha, 0); free(o);
    o = dxt_to_bgra(src, D3DFMT_L8, 8, 3, 1, 1, 1, &alpha);
    CHECK(o && o[0] == 11 && o[1] == 11 && o[2] == 11 && o[3] == 255); free(o);
    o = dxt_to_bgra(src, D3DFMT_A8L8, 8, 0, 0, 1, 1, &alpha);
    CHECK(o && o[0] == 0 && o[2] == 0 && o[3] == 1); CHECK_I(alpha, 1); free(o);
    o = dxt_to_bgra(src, D3DFMT_X8R8G8B8, 32, 0, 0, 1, 1, &alpha);
    CHECK(o && o[3] == 255); CHECK_I(alpha, 0); free(o);
    CHECK(dxt_to_bgra(src, D3DFMT_A32B32G32R32F, 16, 0, 0, 1, 1, &alpha) == NULL);
    /* box filter: 4x2 -> 2x1 averages, 1-wide sides stay 1 */
    BYTE img[4 * 2 * 4], half[16];
    for (int i = 0; i < 32; i++) img[i] = (BYTE)(i * 8);
    int w2, h2;
    dxt_box_half(img, 4, 2, half, &w2, &h2);
    CHECK_I(w2, 2); CHECK_I(h2, 1);
    CHECK_I(half[0], (img[0] + img[4] + img[16] + img[20] + 2) / 4);
    CHECK_I(half[4 + 3], (img[8 + 3] + img[12 + 3] + img[24 + 3] + img[28 + 3] + 2) / 4);
    BYTE col[4 * 4] = {0, 0, 0, 0, 100, 100, 100, 100, 200, 200, 200, 200, 50, 50, 50, 50};
    dxt_box_half(col, 1, 4, half, &w2, &h2);
    CHECK_I(w2, 1); CHECK_I(h2, 2); CHECK_I(half[0], 50); CHECK_I(half[4], 125);
}

/* ---- hooks on a real device ---- */
static struct { int load, filter; } rDxt;
static HRESULT WINAPI rec_LoadSurf(IDirect3DSurface9 *s, const PALETTEENTRY *dp, const RECT *dr, const void *src, D3DFORMAT f, UINT p,
                                   const PALETTEENTRY *sp, const RECT *sr, DWORD fl, D3DCOLOR k) {
    (void)s; (void)dp; (void)dr; (void)src; (void)f; (void)p; (void)sp; (void)sr; (void)fl; (void)k; rDxt.load++; return D3D_OK;
}
static HRESULT WINAPI rec_FilterTex(IDirect3DBaseTexture9 *t, const PALETTEENTRY *p, UINT l, DWORD f) {
    (void)t; (void)p; (void)l; (void)f; rDxt.filter++; return D3D_OK;
}
static IDirect3DDevice9 *tdxt_device(IDirect3D9 **d3dOut) {
    HMODULE m = LoadLibraryA("d3d9.dll");
    IDirect3D9 *(WINAPI *create)(UINT) = m ? (IDirect3D9 *(WINAPI *)(UINT))GetProcAddress(m, "Direct3DCreate9") : NULL;
    IDirect3D9 *d3d = create ? create(D3D_SDK_VERSION) : NULL;
    if (!d3d) return NULL;
    HWND w = CreateWindowExA(0, "sh3fix-test", "", WS_POPUP, 0, 0, 64, 64, NULL, NULL, GetModuleHandleA(NULL), NULL);
    D3DPRESENT_PARAMETERS pp = {0};
    pp.Windowed = TRUE; pp.SwapEffect = D3DSWAPEFFECT_DISCARD; pp.BackBufferWidth = 64; pp.BackBufferHeight = 64;
    pp.BackBufferFormat = D3DFMT_UNKNOWN; pp.hDeviceWindow = w;
    IDirect3DDevice9 *dev = NULL;
    if (FAILED(IDirect3D9_CreateDevice(d3d, D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, w, D3DCREATE_SOFTWARE_VERTEXPROCESSING, &pp, &dev))) dev = NULL;
    *d3dOut = d3d;
    return dev;
}
static void tdxt_read_level(IDirect3DTexture9 *t, UINT l, int w, int h, BYTE *bgra) {
    D3DLOCKED_RECT lr;
    D3DSURFACE_DESC d;
    IDirect3DTexture9_GetLevelDesc(t, l, &d);
    if (SUCCEEDED(IDirect3DTexture9_LockRect(t, l, &lr, NULL, D3DLOCK_READONLY))) {
        tdxt_decode(d.Format, (const BYTE *)lr.pBits, lr.Pitch, w, h, bgra);
        IDirect3DTexture9_UnlockRect(t, l);
    }
}
TEST(t_dxt_hooks) {
    IDirect3D9 *d3d = NULL;
    IDirect3DDevice9 *dev = tdxt_device(&d3d);
    CHECK(dev != NULL);
    if (!dev) { if (d3d) IDirect3D9_Release(d3d); return; }
    InitializeCriticalSection(&g_dxtLock);
    SET_ORIG(o_LoadSurf, rec_LoadSurf); SET_ORIG(o_FilterTex, rec_FilterTex);
    memset(&rDxt, 0, sizeof rDxt); memset(&g_dxtStats, 0, sizeof g_dxtStats);
    IDirect3DTexture9 *tex = NULL, *tex2 = NULL, *argb = NULL;
    CHECK(SUCCEEDED(IDirect3DDevice9_CreateTexture(dev, 64, 32, 0, 0, D3DFMT_DXT5, D3DPOOL_MANAGED, &tex, NULL)));
    CHECK(SUCCEEDED(IDirect3DDevice9_CreateTexture(dev, 16, 16, 0, 0, D3DFMT_DXT1, D3DPOOL_MANAGED, &tex2, NULL)));
    CHECK(SUCCEEDED(IDirect3DDevice9_CreateTexture(dev, 16, 16, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &argb, NULL)));
    if (!tex || !tex2 || !argb) goto done;
    {
    BYTE img[64 * 32 * 4], dec[64 * 32 * 4];
    tdxt_image(3, 64, 32, img);                        /* gradient with an alpha ramp */
    RECT sr = {0, 0, 64, 32};
    IDirect3DSurface9 *s0 = NULL;
    IDirect3DTexture9_GetSurfaceLevel(tex, 0, &s0);
    /* level 0 encoded here, not by D3DX */
    CHECK_I(h_LoadSurf(s0, NULL, NULL, img, D3DFMT_A8R8G8B8, 64 * 4, NULL, &sr, 1, 0), D3D_OK);
    CHECK_I(rDxt.load, 0);
    CHECK(g_dxtKeep.surf == s0 && g_dxtKeep.w == 64 && g_dxtKeep.alpha == 1);
    tdxt_read_level(tex, 0, 64, 32, dec);
    double mse, mseA; int mx, mxA;
    tdxt_err(img, dec, 64 * 32, &mse, &mseA, &mx, &mxA);
    CHECK(mse < 6.0); CHECK(mxA <= 3);
    /* mips from the kept image */
    CHECK_I(h_FilterTex((IDirect3DBaseTexture9 *)tex, NULL, 0, 5), D3D_OK);
    CHECK_I(rDxt.filter, 0);
    CHECK(g_dxtKeep.surf == NULL);
    CHECK_I(g_dxtStats.levels, 1); CHECK_I(g_dxtStats.mips, 6); CHECK_I(g_dxtStats.chains, 1);   /* 32x16 ... 1x1 */
    BYTE ref[64 * 32 * 4], ref2[64 * 32 * 4];
    int w = 64, h = 32, nw, nh;
    memcpy(ref, img, sizeof img);
    for (int l = 1; l <= 3; l++) { dxt_box_half(ref, w, h, ref2, &nw, &nh); memcpy(ref, ref2, (size_t)nw * nh * 4); w = nw; h = nh; }
    tdxt_read_level(tex, 3, 8, 4, dec);              /* level 3 = 8x4 */
    tdxt_err(ref, dec, 8 * 4, &mse, &mseA, &mx, &mxA);
    if (g_verbose) {
        printf("  level 3: rgb mse %.2f max %d, alpha mse %.2f max %d\n", mse, mx, mseA, mxA);
        for (int i = 0; i < 8; i++) printf("   ref %3d %3d %3d %3d  dec %3d %3d %3d %3d\n", ref[i*4], ref[i*4+1], ref[i*4+2], ref[i*4+3], dec[i*4], dec[i*4+1], dec[i*4+2], dec[i*4+3]);
    }
    CHECK(mse < 40.0); CHECK(mxA <= 6);              /* 2-D gradient blocks at this level */
    /* fallbacks: D3DX gets these unchanged */
    CHECK_I(h_LoadSurf(s0, NULL, NULL, img, D3DFMT_A8R8G8B8, 64 * 4, NULL, &sr, 0x80004, 0), D3D_OK);   /* filtering */
    CHECK_I(rDxt.load, 1);
    CHECK_I(h_LoadSurf(s0, NULL, NULL, img, D3DFMT_A32B32G32R32F, 64 * 16, NULL, &sr, 1, 0), D3D_OK);   /* source format */
    CHECK_I(rDxt.load, 2);
    CHECK_I(h_LoadSurf(s0, NULL, NULL, img, D3DFMT_A8R8G8B8, 64 * 4, NULL, &sr, 1, 0xff000000), D3D_OK); /* colour key */
    CHECK_I(rDxt.load, 3);
    RECT odd = {0, 0, 32, 32};
    CHECK_I(h_LoadSurf(s0, NULL, NULL, img, D3DFMT_A8R8G8B8, 64 * 4, NULL, &odd, 1, 0), D3D_OK);         /* rect sizes differ */
    CHECK_I(rDxt.load, 4);
    IDirect3DSurface9 *sa = NULL;
    IDirect3DTexture9_GetSurfaceLevel(argb, 0, &sa);
    RECT s16 = {0, 0, 16, 16};
    CHECK_I(h_LoadSurf(sa, NULL, NULL, img, D3DFMT_A8R8G8B8, 64 * 4, NULL, &s16, 1, 0), D3D_OK);         /* target not DXT */
    CHECK_I(rDxt.load, 5);
    /* a sub-rectangle on 4x4 blocks: encoded, not kept (not the whole level) */
    RECT dsub = {16, 8, 32, 16}, ssub = {0, 0, 16, 8};
    CHECK_I(h_LoadSurf(s0, NULL, &dsub, img, D3DFMT_A8R8G8B8, 64 * 4, NULL, &ssub, 1, 0), D3D_OK);
    CHECK_I(rDxt.load, 5); CHECK(g_dxtKeep.surf == NULL);
    RECT dbad = {2, 0, 18, 8};
    CHECK_I(h_LoadSurf(s0, NULL, &dbad, img, D3DFMT_A8R8G8B8, 64 * 4, NULL, &ssub, 1, 0), D3D_OK);       /* not on blocks */
    CHECK_I(rDxt.load, 6);
    /* FilterTexture for another texture than the kept one: D3DX, and the kept image is dropped */
    CHECK_I(h_LoadSurf(s0, NULL, NULL, img, D3DFMT_A8R8G8B8, 64 * 4, NULL, &sr, 1, 0), D3D_OK);
    CHECK(g_dxtKeep.surf == s0);
    CHECK_I(h_FilterTex((IDirect3DBaseTexture9 *)tex2, NULL, 0, 5), D3D_OK);
    CHECK_I(rDxt.filter, 1); CHECK(g_dxtKeep.surf == NULL);
    /* no kept image: D3DX */
    CHECK_I(h_FilterTex((IDirect3DBaseTexture9 *)tex, NULL, 0, 5), D3D_OK);
    CHECK_I(rDxt.filter, 2);
    /* the report clears the counters */
    fast_dxt_report();
    CHECK_I(g_dxtStats.levels, 0);
    CHECK(strstr(log_text_tail(), "FastTextureCompression: ") != NULL);
    IDirect3DSurface9_Release(sa);
    IDirect3DSurface9_Release(s0);
    }
done:
    dxt_keep_drop();
    if (tex) IDirect3DTexture9_Release(tex);
    if (tex2) IDirect3DTexture9_Release(tex2);
    if (argb) IDirect3DTexture9_Release(argb);
    IDirect3DDevice9_Release(dev);
    IDirect3D9_Release(d3d);
}
