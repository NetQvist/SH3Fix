// dxt.c - fast DXT1/DXT3/DXT5 block encoder for [Loading] FastTextureCompression (hooks in loading.c).
// Kernel.dll compresses most textures to DXT at every load with its statically linked D3DX, whose float encoder
// (Kernel 0x10038a41, with error diffusion of the alpha) was about half of the loading time (docs/loading.md).
// This encoder is our own (no third-party code): per 4x4 block the colour endpoints come from the block's principal
// axis (power iteration on the colour covariance), are refined twice by least squares on the chosen indices, and the
// result with the lowest squared RGB error is kept. Single-colour blocks use endpoint tables that hit the colour
// exactly through the 2/3 interpolant. DXT1 with alpha: texels with alpha < 128 become the transparent index
// (3-colour mode); D3DX instead diffuses the alpha error over the block before thresholding. DXT3: 4-bit alpha,
// rounded. DXT5: interpolated alpha, 8-value mode, or the 6-value mode with exact 0/255 when that is better.
// Texels are BGRA bytes (D3DFMT_A8R8G8B8 order in memory).
#include "sh3fix.h"
#include <math.h>

static BYTE g_dxtSingle5[256][2], g_dxtSingle6[256][2];   /* endpoints (e0, e1) with 2/3*e0 + 1/3*e1 closest to v */
static volatile LONG g_dxtTablesDone;

static int dxt_exp5(int v) { return (v << 3) | (v >> 2); }
static int dxt_exp6(int v) { return (v << 2) | (v >> 4); }

static void dxt_tables(void) {
    if (g_dxtTablesDone) return;
    for (int v = 0; v < 256; v++) {
        for (int bits = 5; bits <= 6; bits++) {
            int n = 1 << bits, best = 1 << 30, b0 = 0, b1 = 0;
            for (int a = 0; a < n; a++)
                for (int b = 0; b < n; b++) {
                    int ea = bits == 5 ? dxt_exp5(a) : dxt_exp6(a), eb = bits == 5 ? dxt_exp5(b) : dxt_exp6(b);
                    int e = abs((2 * ea + eb) / 3 - v) * 100 + abs(a - b);   /* exact first, then close endpoints */
                    if (e < best) { best = e; b0 = a; b1 = b; }
                }
            BYTE *t = bits == 5 ? g_dxtSingle5[v] : g_dxtSingle6[v];
            t[0] = (BYTE)b0; t[1] = (BYTE)b1;
        }
    }
    InterlockedExchange(&g_dxtTablesDone, 1);
}

static WORD dxt_pack565(int r, int g, int b) { return (WORD)((r << 11) | (g << 5) | b); }
static WORD dxt_quant565(float r, float g, float b) {
    int qr = (int)(r * 31.0f / 255.0f + 0.5f), qg = (int)(g * 63.0f / 255.0f + 0.5f), qb = (int)(b * 31.0f / 255.0f + 0.5f);
    if (qr < 0) qr = 0; if (qr > 31) qr = 31;
    if (qg < 0) qg = 0; if (qg > 63) qg = 63;
    if (qb < 0) qb = 0; if (qb > 31) qb = 31;
    return dxt_pack565(qr, qg, qb);
}
static void dxt_unpack565(WORD c, int *rgb) {
    rgb[0] = dxt_exp5(c >> 11); rgb[1] = dxt_exp6((c >> 5) & 63); rgb[2] = dxt_exp5(c & 31);
}

/* Palette of a colour block as a decoder builds it (4 entries; entry 3 in 3-colour mode is transparent black). */
static void dxt_palette(WORD c0, WORD c1, int pal[4][3]) {
    dxt_unpack565(c0, pal[0]); dxt_unpack565(c1, pal[1]);
    for (int k = 0; k < 3; k++) {
        if (c0 > c1) {
            pal[2][k] = (2 * pal[0][k] + pal[1][k]) / 3;
            pal[3][k] = (pal[0][k] + 2 * pal[1][k]) / 3;
        } else {
            pal[2][k] = (pal[0][k] + pal[1][k]) / 2;
            pal[3][k] = 0;
        }
    }
}

/* Order the endpoints for the mode, pick each texel's index and return the squared error over the used texels.
   four = 4-colour mode wanted (no transparent texels); mask bit i = texel i is transparent (3-colour mode). */
static unsigned dxt_finish(const BYTE *px, unsigned mask, int four, WORD a, WORD b, WORD *c0, WORD *c1, DWORD *idx) {
    if (four) { *c0 = a > b ? a : b; *c1 = a > b ? b : a; }   /* equal: 3-colour mode, indices 0..2 only */
    else { *c0 = a < b ? a : b; *c1 = a < b ? b : a; }
    int pal[4][3];
    dxt_palette(*c0, *c1, pal);
    int nIdx = *c0 > *c1 ? 4 : 3;
    unsigned err = 0;
    DWORD bits = 0;
    for (int i = 0; i < 16; i++) {
        int sel;
        if (mask & (1u << i)) sel = 3;
        else {
            const BYTE *p = px + i * 4;
            int best = 1 << 30; sel = 0;
            for (int k = 0; k < nIdx; k++) {
                int dr = pal[k][0] - p[2], dg = pal[k][1] - p[1], db = pal[k][2] - p[0];
                int e = dr * dr + dg * dg + db * db;
                if (e < best) { best = e; sel = k; }
            }
            err += (unsigned)best;
        }
        bits |= (DWORD)sel << (2 * i);
    }
    *idx = bits;
    return err;
}

/* Least-squares endpoints for the given indices (in 8-bit colour space). Returns 0 when the system is singular. */
static int dxt_refine(const BYTE *px, unsigned mask, DWORD idx, WORD c0, WORD c1, float *e0, float *e1) {
    static const float w4[4][2] = {{1, 0}, {0, 1}, {2.0f / 3, 1.0f / 3}, {1.0f / 3, 2.0f / 3}};
    static const float w3[4][2] = {{1, 0}, {0, 1}, {0.5f, 0.5f}, {0, 0}};
    const float (*w)[2] = c0 > c1 ? w4 : w3;
    float aa = 0, ab = 0, bb = 0, ax[3] = {0}, bx[3] = {0};
    for (int i = 0; i < 16; i++) {
        if (mask & (1u << i)) continue;
        int s = (idx >> (2 * i)) & 3;
        float wa = w[s][0], wb = w[s][1];
        const BYTE *p = px + i * 4;
        float x[3] = {p[2], p[1], p[0]};
        aa += wa * wa; ab += wa * wb; bb += wb * wb;
        for (int k = 0; k < 3; k++) { ax[k] += wa * x[k]; bx[k] += wb * x[k]; }
    }
    float det = aa * bb - ab * ab;
    if (fabsf(det) < 1e-6f) return 0;
    for (int k = 0; k < 3; k++) {
        e0[k] = (ax[k] * bb - bx[k] * ab) / det;
        e1[k] = (bx[k] * aa - ax[k] * ab) / det;
    }
    return 1;
}

/* Colour part of a block: 8 bytes. alpha1 = DXT1 with 1-bit alpha (texels with alpha < 128 transparent). */
static void dxt_color_block(const BYTE *px, BYTE *out, int alpha1) {
    unsigned mask = 0;
    int n = 0;
    if (alpha1)
        for (int i = 0; i < 16; i++) if (px[i * 4 + 3] < 128) mask |= 1u << i;
    float mean[3] = {0, 0, 0};
    int mn[3] = {255, 255, 255}, mx[3] = {0, 0, 0};
    for (int i = 0; i < 16; i++) {
        if (mask & (1u << i)) continue;
        const BYTE *p = px + i * 4;
        int c[3] = {p[2], p[1], p[0]};
        for (int k = 0; k < 3; k++) { mean[k] += c[k]; if (c[k] < mn[k]) mn[k] = c[k]; if (c[k] > mx[k]) mx[k] = c[k]; }
        n++;
    }
    WORD c0, c1;
    DWORD idx;
    if (!n) {                                          /* all transparent */
        out[0] = out[1] = out[2] = out[3] = 0;
        out[4] = out[5] = out[6] = out[7] = 0xff;
        return;
    }
    int four = mask == 0;
    if (mn[0] == mx[0] && mn[1] == mx[1] && mn[2] == mx[2]) {   /* one colour */
        WORD a, b;
        if (four) {
            a = dxt_pack565(g_dxtSingle5[mn[0]][0], g_dxtSingle6[mn[1]][0], g_dxtSingle5[mn[2]][0]);
            b = dxt_pack565(g_dxtSingle5[mn[0]][1], g_dxtSingle6[mn[1]][1], g_dxtSingle5[mn[2]][1]);
        } else a = b = dxt_quant565((float)mn[0], (float)mn[1], (float)mn[2]);
        unsigned e1 = dxt_finish(px, mask, four, a, b, &c0, &c1, &idx);
        WORD q = dxt_quant565((float)mn[0], (float)mn[1], (float)mn[2]), d0, d1;
        DWORD idx2;
        if (dxt_finish(px, mask, four, q, q, &d0, &d1, &idx2) < e1) { c0 = d0; c1 = d1; idx = idx2; }
    } else {
        for (int k = 0; k < 3; k++) mean[k] /= (float)n;
        float cov[6] = {0};                            /* rr rg rb gg gb bb */
        for (int i = 0; i < 16; i++) {
            if (mask & (1u << i)) continue;
            const BYTE *p = px + i * 4;
            float r = p[2] - mean[0], g = p[1] - mean[1], b = p[0] - mean[2];
            cov[0] += r * r; cov[1] += r * g; cov[2] += r * b; cov[3] += g * g; cov[4] += g * b; cov[5] += b * b;
        }
        float v[3] = {(float)(mx[0] - mn[0]), (float)(mx[1] - mn[1]), (float)(mx[2] - mn[2])};
        for (int it = 0; it < 4; it++) {
            float x = v[0] * cov[0] + v[1] * cov[1] + v[2] * cov[2];
            float y = v[0] * cov[1] + v[1] * cov[3] + v[2] * cov[4];
            float z = v[0] * cov[2] + v[1] * cov[4] + v[2] * cov[5];
            float m = fabsf(x); if (fabsf(y) > m) m = fabsf(y); if (fabsf(z) > m) m = fabsf(z);
            if (m < 1e-6f) break;
            v[0] = x / m; v[1] = y / m; v[2] = z / m;
        }
        float lo = 1e30f, hi = -1e30f;
        int ilo = 0, ihi = 0;
        for (int i = 0; i < 16; i++) {
            if (mask & (1u << i)) continue;
            const BYTE *p = px + i * 4;
            float d = p[2] * v[0] + p[1] * v[1] + p[0] * v[2];
            if (d < lo) { lo = d; ilo = i; }
            if (d > hi) { hi = d; ihi = i; }
        }
        const BYTE *pl = px + ilo * 4, *ph = px + ihi * 4;
        WORD a = dxt_quant565(ph[2], ph[1], ph[0]), b = dxt_quant565(pl[2], pl[1], pl[0]);
        unsigned err = dxt_finish(px, mask, four, a, b, &c0, &c1, &idx);
        for (int it = 0; it < 2 && err; it++) {
            float e0[3], e1[3];
            if (!dxt_refine(px, mask, idx, c0, c1, e0, e1)) break;
            WORD r0, r1;
            DWORD ridx;
            unsigned rerr = dxt_finish(px, mask, four, dxt_quant565(e0[0], e0[1], e0[2]), dxt_quant565(e1[0], e1[1], e1[2]),
                                       &r0, &r1, &ridx);
            if (rerr >= err) break;
            err = rerr; c0 = r0; c1 = r1; idx = ridx;
        }
    }
    out[0] = (BYTE)c0; out[1] = (BYTE)(c0 >> 8); out[2] = (BYTE)c1; out[3] = (BYTE)(c1 >> 8);
    out[4] = (BYTE)idx; out[5] = (BYTE)(idx >> 8); out[6] = (BYTE)(idx >> 16); out[7] = (BYTE)(idx >> 24);
}

/* DXT3 alpha: 16 x 4 bits, rounded. */
static void dxt_alpha4_block(const BYTE *px, BYTE *out) {
    for (int i = 0; i < 8; i++) {
        int a0 = (px[(2 * i) * 4 + 3] + 8) / 17, a1 = (px[(2 * i + 1) * 4 + 3] + 8) / 17;
        out[i] = (BYTE)(a0 | (a1 << 4));
    }
}

/* DXT5 alpha: endpoints + 16 x 3-bit indices. Returns the squared error of the chosen mode (for the tests). */
static unsigned dxt_alpha_try(const BYTE *px, int a0, int a1, BYTE *out) {
    int pal[8];
    pal[0] = a0; pal[1] = a1;
    if (a0 > a1) for (int i = 2; i < 8; i++) pal[i] = ((8 - i) * a0 + (i - 1) * a1) / 7;
    else { for (int i = 2; i < 6; i++) pal[i] = ((6 - i) * a0 + (i - 1) * a1) / 5; pal[6] = 0; pal[7] = 255; }
    unsigned err = 0;
    unsigned long long bits = 0;
    for (int i = 0; i < 16; i++) {
        int a = px[i * 4 + 3], best = 1 << 30, sel = 0;
        for (int k = 0; k < 8; k++) { int d = (pal[k] - a) * (pal[k] - a); if (d < best) { best = d; sel = k; } }
        err += (unsigned)best;
        bits |= (unsigned long long)sel << (3 * i);
    }
    out[0] = (BYTE)a0; out[1] = (BYTE)a1;
    for (int i = 0; i < 6; i++) out[2 + i] = (BYTE)(bits >> (8 * i));
    return err;
}
static void dxt_alpha8_block(const BYTE *px, BYTE *out) {
    int mn = 255, mx = 0, mn6 = 255, mx6 = 0, ends = 0;
    for (int i = 0; i < 16; i++) {
        int a = px[i * 4 + 3];
        if (a < mn) mn = a; if (a > mx) mx = a;
        if (a == 0 || a == 255) ends = 1;
        else { if (a < mn6) mn6 = a; if (a > mx6) mx6 = a; }
    }
    if (mn == mx) { dxt_alpha_try(px, mx, mx, out); return; }
    unsigned e8 = dxt_alpha_try(px, mx, mn, out);
    if (!ends || !e8) return;
    if (mn6 > mx6) mn6 = mx6 = 0;                      /* only 0 and 255 */
    BYTE alt[8];
    if (dxt_alpha_try(px, mn6, mx6, alt) < e8) memcpy(out, alt, 8);
}

/* Encode a w x h BGRA image (rows src, srcPitch bytes apart) as fmt (DXT1/3/5) into dst (dstPitch bytes per row of
   blocks). Partial edge blocks repeat the last column/row. alpha1: DXT1 with 1-bit alpha. */
void dxt_encode(D3DFORMAT fmt, const BYTE *src, int srcPitch, int w, int h, BYTE *dst, int dstPitch, int alpha1) {
    dxt_tables();
    int bsize = fmt == D3DFMT_DXT1 ? 8 : 16;
    BYTE px[64];
    for (int by = 0; by < h; by += 4) {
        BYTE *o = dst + (size_t)(by / 4) * dstPitch;
        for (int bx = 0; bx < w; bx += 4, o += bsize) {
            for (int y = 0; y < 4; y++) {
                int sy = by + y < h ? by + y : h - 1;
                const BYTE *row = src + (size_t)sy * srcPitch;
                for (int x = 0; x < 4; x++) {
                    int sx = bx + x < w ? bx + x : w - 1;
                    memcpy(px + (y * 4 + x) * 4, row + sx * 4, 4);
                }
            }
            if (fmt == D3DFMT_DXT1) dxt_color_block(px, o, alpha1);
            else {
                if (fmt == D3DFMT_DXT3) dxt_alpha4_block(px, o); else dxt_alpha8_block(px, o);
                dxt_color_block(px, o + 8, 0);
            }
        }
    }
}

/* The same, spread over the Windows thread pool: the image is cut into strips of block rows; the calling thread
   encodes strips too and returns when every strip is written and every submitted callback has finished with the job.
   Levels under DXT_MT_MIN_BLOCKS blocks are encoded on the calling thread. Returns the number of threads used. */
#define DXT_MT_MIN_BLOCKS 1024
#define DXT_MT_STRIP 4                                 /* block rows per strip */
typedef struct {
    D3DFORMAT fmt; const BYTE *src; int srcPitch, w, h; BYTE *dst; int dstPitch, alpha1;
    int strips; volatile LONG next, exited; LONG submitted; HANDLE allOut;
} DxtJob;
static void dxt_job_run(DxtJob *j) {
    LONG s;
    while ((s = InterlockedIncrement(&j->next) - 1) < j->strips) {
        int by = s * DXT_MT_STRIP * 4, rows = j->h - by < DXT_MT_STRIP * 4 ? j->h - by : DXT_MT_STRIP * 4;
        dxt_encode(j->fmt, j->src + (size_t)by * j->srcPitch, j->srcPitch, j->w, rows,
                   j->dst + (size_t)(by / 4) * j->dstPitch, j->dstPitch, j->alpha1);
    }
}
static VOID CALLBACK dxt_job_cb(PTP_CALLBACK_INSTANCE inst, PVOID ctx) {
    (void)inst;
    DxtJob *j = (DxtJob *)ctx;
    HANDLE ev = j->allOut;
    LONG submitted = j->submitted;
    dxt_job_run(j);
    if (InterlockedIncrement(&j->exited) == submitted) SetEvent(ev);   /* j is not touched after this */
}
static int g_dxtThreads;                               /* 0 = not decided yet */
int dxt_encode_mt(D3DFORMAT fmt, const BYTE *src, int srcPitch, int w, int h, BYTE *dst, int dstPitch, int alpha1) {
    dxt_tables();                                      /* before any worker can need them */
    if (!g_dxtThreads) {
        SYSTEM_INFO si; GetSystemInfo(&si);
        g_dxtThreads = si.dwNumberOfProcessors > 16 ? 16 : si.dwNumberOfProcessors < 1 ? 1 : (int)si.dwNumberOfProcessors;
    }
    int blocks = ((w + 3) / 4) * ((h + 3) / 4), strips = ((h + 3) / 4 + DXT_MT_STRIP - 1) / DXT_MT_STRIP;
    int helpers = g_dxtThreads - 1 < strips - 1 ? g_dxtThreads - 1 : strips - 1;
    if (blocks < DXT_MT_MIN_BLOCKS || helpers < 1) { dxt_encode(fmt, src, srcPitch, w, h, dst, dstPitch, alpha1); return 1; }
    DxtJob j;
    memset(&j, 0, sizeof j);
    j.fmt = fmt; j.src = src; j.srcPitch = srcPitch; j.w = w; j.h = h; j.dst = dst; j.dstPitch = dstPitch; j.alpha1 = alpha1;
    j.strips = strips;
    j.allOut = CreateEventA(NULL, TRUE, FALSE, NULL);
    if (!j.allOut) { dxt_encode(fmt, src, srcPitch, w, h, dst, dstPitch, alpha1); return 1; }
    j.submitted = helpers;                             /* set before any callback can run */
    int failed = 0;
    for (int i = 0; i < helpers; i++) if (!TrySubmitThreadpoolCallback(dxt_job_cb, &j, NULL)) failed++;
    if (failed) {                                      /* count the callbacks that never start as exited */
        if (InterlockedExchangeAdd(&j.exited, failed) + failed == helpers) SetEvent(j.allOut);
    }
    dxt_job_run(&j);
    WaitForSingleObject(j.allOut, INFINITE);
    CloseHandle(j.allOut);
    return 1 + helpers - failed;
}

/* Source texels to BGRA. Returns NULL for source formats we don't take (the caller leaves those to D3DX). */
BYTE *dxt_to_bgra(const BYTE *src, D3DFORMAT fmt, int pitch, int x0, int y0, int w, int h, int *hasAlpha) {
    int bpp = fmt == D3DFMT_A8R8G8B8 || fmt == D3DFMT_X8R8G8B8 ? 4 : fmt == D3DFMT_R8G8B8 ? 3 :
              fmt == D3DFMT_A8L8 ? 2 : fmt == D3DFMT_L8 ? 1 : 0;
    if (!bpp || w <= 0 || h <= 0) return NULL;
    BYTE *out = (BYTE *)malloc((size_t)w * h * 4);
    if (!out) return NULL;
    int alpha = 0;
    for (int y = 0; y < h; y++) {
        const BYTE *s = src + (size_t)(y0 + y) * pitch + (size_t)x0 * bpp;
        BYTE *d = out + (size_t)y * w * 4;
        for (int x = 0; x < w; x++, s += bpp, d += 4) {
            switch (fmt) {
            case D3DFMT_A8R8G8B8: memcpy(d, s, 4); if (s[3] != 255) alpha = 1; break;
            case D3DFMT_X8R8G8B8: d[0] = s[0]; d[1] = s[1]; d[2] = s[2]; d[3] = 255; break;
            case D3DFMT_R8G8B8:   d[0] = s[0]; d[1] = s[1]; d[2] = s[2]; d[3] = 255; break;
            case D3DFMT_A8L8:     d[0] = d[1] = d[2] = s[0]; d[3] = s[1]; if (s[1] != 255) alpha = 1; break;
            default:              d[0] = d[1] = d[2] = s[0]; d[3] = 255; break;   /* L8 */
            }
        }
    }
    if (hasAlpha) *hasAlpha = alpha;
    return out;
}

/* Next mip level: 2x2 box average (a side of 1 stays 1). */
void dxt_box_half(const BYTE *src, int w, int h, BYTE *dst, int *w2, int *h2) {
    int nw = w > 1 ? w / 2 : 1, nh = h > 1 ? h / 2 : 1;
    for (int y = 0; y < nh; y++) {
        int y0 = h > 1 ? 2 * y : 0, y1 = h > 1 ? (2 * y + 1 < h ? 2 * y + 1 : h - 1) : 0;
        for (int x = 0; x < nw; x++) {
            int x0 = w > 1 ? 2 * x : 0, x1 = w > 1 ? (2 * x + 1 < w ? 2 * x + 1 : w - 1) : 0;
            const BYTE *a = src + ((size_t)y0 * w + x0) * 4, *b = src + ((size_t)y0 * w + x1) * 4;
            const BYTE *c = src + ((size_t)y1 * w + x0) * 4, *d = src + ((size_t)y1 * w + x1) * 4;
            BYTE *o = dst + ((size_t)y * nw + x) * 4;
            for (int k = 0; k < 4; k++) o[k] = (BYTE)((a[k] + b[k] + c[k] + d[k] + 2) / 4);
        }
    }
    *w2 = nw; *h2 = nh;
}
