// loadfast.c - faster mesh preparation and texture upload while loading ([Loading] FastMeshOptimizer, FastTextureUpload).
// Each hook replaces a Kernel.dll function by one that gives byte-identical results, only faster (measured with
// sh3diag in GWX-KC, docs/loading.md):
//   - the vertex-cache optimiser 0x10015ac0 that sGeometry::CreateDrawList runs on every mesh at every load: after 16
//     steps without a face it looks for the first face not yet emitted by scanning from face 0 again, which is
//     quadratic in the face count. Faces are only ever marked as emitted, so the first unemitted face never moves
//     back: a cursor that keeps its place gives the same face. Everything else is the original algorithm.
//   - the TGA run-length row reader 0x1001bd90 (gliReadTGA): it repeats each pixel of a run with its own `rep movs`.
//   - Kernel's own pixel writer 0x1001b6f0 (texture levels in uncompressed formats): a per-pixel switch through
//     stack variables, here one tight loop per source/target format pair.
//   - the vertex welding inside sGeometry::CreateDrawList (FastVertexWeld): a byte-at-a-time checksum and `rep cmpsb`
//     per face corner, here word-wise.
#include "sh3fix.h"
#include <emmintrin.h>

/* Kernel.dll RVAs (ImageBase 0x10000000). */
#define KERNEL_VC_OPT        0x15ac0    /* vertex-cache optimiser, cdecl(idx, count, base), vertex count in EAX */
#define KERNEL_VC_END_POS    0x68668    /* its globals: position the last run ended at (int) */
#define KERNEL_VC_STEPS      0x77208    /* steps since the last emitted face (int) */
#define KERNEL_VC_CACHE      0x77210    /* 16-entry vertex FIFO (int[16]) */
#define KERNEL_VC_CACHE_POS  0x775f4    /* FIFO position (int) */
#define KERNEL_TGA_RLE_ROW   0x1bd90    /* TGA RLE row reader, cdecl(state, dst, bpp, count, &src) */
#define KERNEL_WRITE_PIXELS  0x1b6f0    /* pixel writer, cdecl(surface, x, y, w, h, DataFormat, src, pitch) */
#define KERNEL_DATA_BYTES    0x56488    /* bytes per pixel of each DataFormat (int[8]) */
#define KERNEL_IAT_MALLOC    0x48134    /* Kernel's CRT malloc import slot */
#define KERNEL_IAT_MSIZE     0x480a4    /* Kernel's CRT _msize import slot */
#define KERNEL_ALLOC_TOTAL   0x77518    /* Kernel's allocated-bytes counter (int) */

static struct { unsigned meshes, checked, mismatches; unsigned long long faces; LONGLONG qpc; } g_vcStats;
static struct { unsigned rows, writes, fallbacks; unsigned long long pixels; LONGLONG qpcRle, qpcWrite; } g_upStats;

/* ---------- vertex-cache optimiser ---------- */
typedef struct { BYTE count, inCache; WORD faces[16]; } VcAdj;   /* 0x22 bytes, as the original's */
typedef struct {
    VcAdj *adj;
    BYTE *emitted;
    WORD *out, *cursor;
    int cache[16], cachePos, steps, endPos, remaining;
} VcState;

/* The face emitter 0x100159a0: the face's three vertices into the FIFO (evicting the oldest), the face taken off each
   vertex's face list, its indices appended to the output. */
static void vc_emit(VcState *s, const WORD *idx, int face, int base) {
    const WORD *tri = idx + face * 3;
    for (int k = 0; k < 3; k++) {
        int v = (int)tri[k] - base;
        VcAdj *e = &s->adj[v];
        if (!e->inCache) {
            int old = s->cache[s->cachePos];
            if (old != -1) s->adj[old].inCache = 0;
            s->cache[s->cachePos] = v;
            if (++s->cachePos >= 16) s->cachePos = 0;
            e->inCache = 1;
        }
        for (int j = 0; j < e->count; j++)
            if ((int)e->faces[j] == face) { e->count--; e->faces[j] = e->faces[e->count]; j--; }
    }
    s->emitted[face] = 1;
    memcpy(s->cursor, tri, 6);
    s->cursor += 3;
    s->remaining--;
    s->steps = 0;
}

/* The optimiser on idx[0..count) (vertex indices base..base+numV-1), in place. Returns 0 when out of memory (idx
   untouched). The final FIFO state is left in *s for the caller. `restart_scan` 1 = the original's scan from face 0
   (reference for the tests), 0 = the cursor. */
static int vc_reorder(VcState *s, int numV, WORD *idx, int count, int base, int restart_scan) {
    int faces = count / 3;
    memset(s, 0, sizeof *s);
    s->out = count > 0 ? (WORD *)malloc((size_t)count * 2) : NULL;
    s->adj = numV > 0 ? (VcAdj *)calloc((size_t)numV, sizeof(VcAdj)) : NULL;
    s->emitted = faces > 0 ? (BYTE *)calloc((size_t)faces, 1) : NULL;
    if ((count > 0 && !s->out) || (numV > 0 && !s->adj) || (faces > 0 && !s->emitted)) {
        free(s->out); free(s->adj); free(s->emitted);
        return 0;
    }
    s->cursor = s->out;
    s->steps = 16; s->cachePos = 0; s->endPos = -1;
    for (int i = 0; i < count; i++) {
        VcAdj *e = &s->adj[(int)idx[i] - base];
        if (e->count < 16) e->faces[e->count++] = (WORD)((unsigned)i / 3);
    }
    for (int i = 0; i < 16; i++) s->cache[i] = -1;
    s->remaining = faces;
    int pos = -1, first = 0;
    if (s->remaining) {
        do {
            if (s->steps == 16) {
                pos = s->cachePos;
                int f = restart_scan ? 0 : first;
                while (f < faces && s->emitted[f]) f++;
                first = f;
                vc_emit(s, idx, f, base);
            }
            int v = s->cache[pos];
            if (v != -1) {
                VcAdj *e = &s->adj[v];
                while (e->count) {
                    vc_emit(s, idx, e->faces[0], base);
                    e = &s->adj[s->cache[pos]];
                }
            }
            s->steps++;
            if (++pos >= 16) pos = 0;
        } while (s->remaining);
        s->endPos = pos;
    }
    if (count > 0) memcpy(idx, s->out, (size_t)count * 2);
    free(s->out); free(s->adj); free(s->emitted);
    s->out = s->cursor = NULL; s->adj = NULL; s->emitted = NULL;
    return 1;
}

/* The original, called with the vertex count in EAX. */
void *sh3fix_vcopt_orig __asm__("sh3fix_vcopt_orig");
__attribute__((naked)) static void vc_call_orig(int numV, WORD *idx, int count, int base) {
    __asm__ volatile (".intel_syntax noprefix\n"
                      "mov eax, dword ptr [esp+4]\n"
                      "push dword ptr [esp+16]\n"
                      "push dword ptr [esp+16]\n"
                      "push dword ptr [esp+16]\n"
                      "call dword ptr [sh3fix_vcopt_orig]\n"
                      "add esp, 12\n"
                      "ret\n"
                      ".att_syntax\n");
}
static void vc_store_globals(const VcState *s) {
    BYTE *k = (BYTE *)g_kernel;
    *(int *)(k + KERNEL_VC_END_POS) = s->endPos;   /* -1 when there was no face, as the original leaves it */
    *(int *)(k + KERNEL_VC_STEPS) = s->steps;
    *(int *)(k + KERNEL_VC_CACHE_POS) = s->cachePos;
    memcpy(k + KERNEL_VC_CACHE, s->cache, sizeof s->cache);
}
static void __cdecl vc_opt_hook(int numV, WORD *idx, int count, int base) __asm__("sh3fix_vc_opt_hook") __attribute__((used));
static void __cdecl vc_opt_hook(int numV, WORD *idx, int count, int base) {
    LARGE_INTEGER t0, t1;
    QueryPerformanceCounter(&t0);
    VcState s;
    if (cfg.ld_fast_mesh == 2 && count > 0) {
        /* check mode: ours on a copy, the original on the real indices; the original's result is kept */
        WORD *copy = (WORD *)malloc((size_t)count * 2);
        if (copy) {
            memcpy(copy, idx, (size_t)count * 2);
            int ok = vc_reorder(&s, numV, copy, count, base, 0);
            vc_call_orig(numV, idx, count, base);
            g_vcStats.checked++;
            if (ok && memcmp(copy, idx, (size_t)count * 2) && ++g_vcStats.mismatches <= 20)
                slog("FastMeshOptimizer check: mesh with %d vertices, %d indices (base %d) differs from the game's", numV, count, base);
            free(copy);
        } else vc_call_orig(numV, idx, count, base);
    } else if (vc_reorder(&s, numV, idx, count, base, 0)) {
        vc_store_globals(&s);
    } else {
        vc_call_orig(numV, idx, count, base);   /* out of memory: the original (same allocations, may fail alike) */
    }
    QueryPerformanceCounter(&t1);
    g_vcStats.meshes++;
    g_vcStats.faces += count > 0 ? (unsigned)count / 3 : 0;
    g_vcStats.qpc += t1.QuadPart - t0.QuadPart;
}
__attribute__((naked)) static void h_VcOptStub(void) {
    __asm__ volatile (".intel_syntax noprefix\n"
                      "push dword ptr [esp+12]\n"   /* base */
                      "push dword ptr [esp+12]\n"   /* count */
                      "push dword ptr [esp+12]\n"   /* idx */
                      "push eax\n"                  /* vertex count */
                      "call sh3fix_vc_opt_hook\n"
                      "add esp, 16\n"
                      "ret\n"
                      ".att_syntax\n");
}

/* ---------- TGA run-length row reader ---------- */
typedef struct { BYTE *buf; int len, pos; } TgaRle;   /* gliReadTGA's state: a packet that ran past a row */
typedef BYTE *(*TgaAllocFn)(int size);

/* One row: count pixels of bpp bytes from *src into dst. A packet that doesn't fit is decoded into st->buf (allocated
   with `alloc` on first use, bpp * 128 bytes, freed by gliReadTGA) and handed out over the next calls. */
static void tga_rle_row(TgaRle *st, BYTE *dst, int bpp, int count, const BYTE **src, TgaAllocFn alloc) {
    int total = bpp * count, pos = 0;
    if (total <= 0) return;
    do {
        if (st->pos < st->len) {
            int n = st->len - st->pos;
            if (total - pos < n) n = total - pos;
            memcpy(dst + pos, st->buf + st->pos, (size_t)n);
            st->pos += n; pos += n;
            if (st->pos >= st->len) st->len = st->pos = 0;
            if (pos >= total) break;
        }
        BYTE hdr = *(*src)++;
        int n = ((hdr & 0x7f) + 1) * bpp, end = pos + n;
        BYTE *t;
        if (end <= total) t = dst + pos;
        else {
            if (!st->buf) st->buf = alloc(bpp * 128);
            t = st->buf;
        }
        if (hdr & 0x80) {
            memcpy(t, *src, (size_t)bpp);
            *src += bpp;
            if (bpp == 1) memset(t + 1, t[0], (size_t)(n - 1));
            else if (bpp == 4) { DWORD v; memcpy(&v, t, 4); for (int i = 4; i < n; i += 4) memcpy(t + i, &v, 4); }
            else for (int f = bpp; f < n;) { int c = f < n - f ? f : n - f; memcpy(t + f, t, (size_t)c); f += c; }
        } else {
            memcpy(t, *src, (size_t)n);
            *src += n;
        }
        if (t == st->buf) st->len = n;
        else pos = end;
    } while (pos < total);
}
static BYTE *tga_kernel_alloc(int size) {
    if (!size) return NULL;
    void *(__cdecl *m)(size_t) = *(void *(__cdecl **)(size_t))(g_kernel + KERNEL_IAT_MALLOC);
    size_t (__cdecl *ms)(void *) = *(size_t (__cdecl **)(void *))(g_kernel + KERNEL_IAT_MSIZE);
    BYTE *p = (BYTE *)m((size_t)size);
    if (p) *(int *)(g_kernel + KERNEL_ALLOC_TOTAL) += (int)ms(p);   /* Kernel's free subtracts it again */
    return p;
}
static void (__cdecl *o_TgaRle)(TgaRle *, BYTE *, int, int, const BYTE **);
static void __cdecl h_TgaRle(TgaRle *st, BYTE *dst, int bpp, int count, const BYTE **src) {
    if (bpp < 1 || bpp > 4) { o_TgaRle(st, dst, bpp, count, src); return; }
    LARGE_INTEGER t0, t1;
    QueryPerformanceCounter(&t0);
    tga_rle_row(st, dst, bpp, count, src, tga_kernel_alloc);
    QueryPerformanceCounter(&t1);
    g_upStats.rows++;
    g_upStats.qpcRle += t1.QuadPart - t0.QuadPart;
}

/* ---------- pixel writer ---------- */
/* Target formats the original converts to (others: it returns -1 and the loader goes through D3DX). */
static int px_supported(D3DFORMAT f) {
    switch ((DWORD)f) {
        case 0x14: case 0x15: case 0x16: case 0x17: case 0x18: case 0x19: case 0x1a: case 0x1c: case 0x1e:
        case 0x32: case 0x33: case 0x34: case 0x3c: case 0x3f: return 1;
        default: return 0;
    }
}
/* DataFormat 0 RGBA, 1 grey, 4 BGRA, 5 RGB (the others read no pixel and stay with the original). */
#define PX_LOAD(fmt, s, r, g, b, a) do { \
    if ((fmt) == 0) { r = s[0]; g = s[1]; b = s[2]; a = s[3]; s += 4; } \
    else if ((fmt) == 1) { r = g = b = s[0]; a = 0xff; s += 1; } \
    else if ((fmt) == 4) { b = s[0]; g = s[1]; r = s[2]; a = s[3]; s += 4; } \
    else { r = s[0]; g = s[1]; b = s[2]; a = 0xff; s += 3; } } while (0)
static inline __attribute__((always_inline)) void px_row_t(DWORD df, const int fmt, const BYTE *s, int w, BYTE *line, int x) {
    unsigned r, g, b, a;
    switch (df) {
        case 0x14: { BYTE *p = line + x * 3; for (int i = 0; i < w; i++, p += 3) { PX_LOAD(fmt, s, r, g, b, a); (void)a; p[0] = (BYTE)b; p[1] = (BYTE)g; p[2] = (BYTE)r; } break; }
        case 0x15: case 0x16: { BYTE *p = line + x * 4; for (int i = 0; i < w; i++, p += 4) { PX_LOAD(fmt, s, r, g, b, a); p[0] = (BYTE)b; p[1] = (BYTE)g; p[2] = (BYTE)r; p[3] = (BYTE)a; } break; }
        case 0x17: { WORD *p = (WORD *)line + x; for (int i = 0; i < w; i++) { PX_LOAD(fmt, s, r, g, b, a); (void)a; p[i] = (WORD)((((r >> 3) << 6 | g >> 2) << 5) | b >> 3); } break; }
        case 0x18: { WORD *p = (WORD *)line + x; for (int i = 0; i < w; i++) { PX_LOAD(fmt, s, r, g, b, a); (void)a; p[i] = (WORD)((((r >> 3) << 5 | g >> 3) << 5) | b >> 3); } break; }
        case 0x19: { WORD *p = (WORD *)line + x; for (int i = 0; i < w; i++) { PX_LOAD(fmt, s, r, g, b, a); p[i] = (WORD)(((((a >> 7) << 5 | r >> 3) << 5 | g >> 3) << 5) | b >> 3); } break; }
        case 0x1a: { WORD *p = (WORD *)line + x; for (int i = 0; i < w; i++) { PX_LOAD(fmt, s, r, g, b, a); p[i] = (WORD)(((((a >> 4) << 4 | r >> 4) << 4 | g >> 4) << 4) | b >> 4); } break; }
        case 0x1e: { WORD *p = (WORD *)line + x; for (int i = 0; i < w; i++) { PX_LOAD(fmt, s, r, g, b, a); (void)a; p[i] = (WORD)((((r >> 4) << 4 | g >> 4) << 4) | b >> 4); } break; }
        case 0x1c: { BYTE *p = line + x; for (int i = 0; i < w; i++) { PX_LOAD(fmt, s, r, g, b, a); (void)r; (void)g; (void)b; p[i] = (BYTE)a; } break; }
        case 0x32: { BYTE *p = line + x; for (int i = 0; i < w; i++) { PX_LOAD(fmt, s, r, g, b, a); (void)a; p[i] = (BYTE)((g * 5 + b * 2 + r * 9) >> 4); } break; }
        case 0x33: { BYTE *p = line + x * 2; for (int i = 0; i < w; i++, p += 2) { PX_LOAD(fmt, s, r, g, b, a); p[0] = (BYTE)((g * 5 + b * 2 + r * 9) >> 4); p[1] = (BYTE)a; } break; }
        case 0x34: { BYTE *p = line + x; for (int i = 0; i < w; i++) { PX_LOAD(fmt, s, r, g, b, a); p[i] = (BYTE)(((g * 5 + b * 2 + r * 9) >> 8) | (a & 0xf0)); } break; }
        case 0x3c: { BYTE *p = line + x * 2; for (int i = 0; i < w; i++, p += 2) { PX_LOAD(fmt, s, r, g, b, a); (void)b; (void)a; p[0] = (BYTE)(r + 0x80); p[1] = (BYTE)(g + 0x80); } break; }
        case 0x3f: { BYTE *p = line + x * 4; for (int i = 0; i < w; i++, p += 4) { PX_LOAD(fmt, s, r, g, b, a); p[0] = (BYTE)(r + 0x80); p[1] = (BYTE)(g + 0x80); p[2] = (BYTE)(b + 0x80); p[3] = (BYTE)(a + 0x80); } break; }
        default: break;
    }
}
/* One row of w pixels of DataFormat fmt (0, 1, 4 or 5) into line at column x, in target format df. */
static void px_row(DWORD df, int fmt, const BYTE *s, int w, BYTE *line, int x) {
    switch (fmt) {
        case 0: px_row_t(df, 0, s, w, line, x); break;
        case 1: px_row_t(df, 1, s, w, line, x); break;
        case 4:
            if (df == 0x15 || df == 0x16) memcpy(line + x * 4, s, (size_t)w * 4);   /* BGRA is A8R8G8B8's byte order */
            else px_row_t(df, 4, s, w, line, x);
            break;
        default: px_row_t(df, 5, s, w, line, x); break;
    }
}
static int px_src_bytes(int fmt) { return fmt == 1 ? 1 : fmt == 5 ? 3 : 4; }
/* The whole write into locked bits: rows `pitch` pixels apart when pitch != 0 (dataBytes: the original's table). */
static void px_write(DWORD df, int fmt, const BYTE *src, int x, int y, int w, int h, int pitch, int dataBytes, BYTE *bits, int bitsPitch) {
    int skip = 0;
    if (pitch) { int k = pitch - w; skip = dataBytes * (k < 0 ? 0 : k); }
    for (int row = 0; row < h; row++) {
        if (w > 0) { px_row(df, fmt, src, w, bits + (row + y) * bitsPitch, x); src += w * px_src_bytes(fmt); }
        src += skip;
    }
}
static int g_pxDataBytes[8];
static int (__cdecl *o_WritePx)(IDirect3DSurface9 *, int, int, int, int, int, const BYTE *, int);
static int __cdecl h_WritePx(IDirect3DSurface9 *s, int x, int y, int w, int h, int fmt, const BYTE *src, int pitch) {
    if (fmt != 0 && fmt != 1 && fmt != 4 && fmt != 5) return o_WritePx(s, x, y, w, h, fmt, src, pitch);
    D3DSURFACE_DESC d;
    if (FAILED(IDirect3DSurface9_GetDesc(s, &d))) { g_upStats.fallbacks++; return o_WritePx(s, x, y, w, h, fmt, src, pitch); }
    if (x < 0 || y < 0 || x + w > (int)d.Width || y + h > (int)d.Height) return 0;
    if (!px_supported(d.Format)) return -1;
    LARGE_INTEGER t0, t1;
    QueryPerformanceCounter(&t0);
    D3DLOCKED_RECT lr;
    if (FAILED(IDirect3DSurface9_LockRect(s, &lr, NULL, D3DLOCK_NOSYSLOCK))) { g_upStats.fallbacks++; return o_WritePx(s, x, y, w, h, fmt, src, pitch); }
    px_write((DWORD)d.Format, fmt, src, x, y, w, h, pitch, g_pxDataBytes[fmt], (BYTE *)lr.pBits, lr.Pitch);
    IDirect3DSurface9_UnlockRect(s);
    QueryPerformanceCounter(&t1);
    g_upStats.writes++;
    g_upStats.pixels += (w > 0 && h > 0) ? (unsigned long long)w * h : 0;
    g_upStats.qpcWrite += t1.QuadPart - t0.QuadPart;
    return 1;
}

/* ---------- vertex welding in sGeometry::CreateDrawList ([Loading] FastVertexWeld) ----------
   For every face corner CreateDrawList (0x10015e50) assembles the vertex in a stack buffer, sums its bytes one at a time
   (the low 10 bits pick one of 1024 buckets of 8 vertex numbers) and compares it with `rep cmpsb` against the bucket's
   entries until an empty slot (0xffff). The block 0x1001639c..0x10016425 is replaced by a jump to weld_frame, which
   does the same on the same stack slots with word-wise sums and compares; at 0x10016425 the game's code goes on (it
   reloads every register it uses). Stack slots of the frame (esp inside the function body):
     +0x10 result: the vertex number (the new vertex count if no match)   +0x14 the vertex count so far
     +0x18 result: the bucket                                             +0x28 the welded vertices (stride apart)
     +0x34 the buffer object (stride at +0x30)                            +0x54 result: the stride
     +0x58 the assembled vertex (0x80 bytes)                              +0x4d8 the buckets, WORD[1024][8] */
#define KERNEL_WELD          0x1639c    /* start of the replaced block */
#define KERNEL_WELD_END      0x16425    /* where the game's code goes on */
static int code_has(const char *what, UINT_PTR rva, const void *bytes, size_t n);
static struct { unsigned long long corners, matched; unsigned checked, mismatches; } g_weldStats;
void *sh3fix_weld_back __asm__("sh3fix_weld_back");
/* SSE2 only in these functions (the build targets plain i686). The sum reads the assembled vertex in 16-byte steps,
   the last step masked: it lies in the frame's 0x80-byte vertex buffer, so up to 0x80 bytes it never reads outside.
   The compare reads whole 16-byte steps only inside the vertex (the welded vertices end at the heap block's end). */
#define WELD_SSE __attribute__((target("sse2")))
WELD_SSE static DWORD weld_sum(const BYTE *v, DWORD n) {
    DWORD s = 0, i = 0;
    if (n <= 0x80) {
        const __m128i zero = _mm_setzero_si128();
        __m128i acc = zero;
        for (; i + 16 <= n; i += 16) acc = _mm_add_epi64(acc, _mm_sad_epu8(_mm_loadu_si128((const __m128i *)(v + i)), zero));
        if (i < n) {
            const __m128i lane = _mm_setr_epi8(0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15);
            __m128i keep = _mm_cmplt_epi8(lane, _mm_set1_epi8((char)(n - i)));
            __m128i x = _mm_and_si128(_mm_loadu_si128((const __m128i *)(v + i)), keep);
            acc = _mm_add_epi64(acc, _mm_sad_epu8(x, zero));
            i = n;
        }
        s = (DWORD)_mm_cvtsi128_si32(acc) + (DWORD)_mm_cvtsi128_si32(_mm_srli_si128(acc, 8));
    }
    for (; i < n; i++) s += v[i];
    return s;
}
WELD_SSE static int weld_eq(const BYTE *a, const BYTE *b, DWORD n) {
    DWORD i = 0;
    for (; i + 16 <= n; i += 16)
        if (_mm_movemask_epi8(_mm_cmpeq_epi8(_mm_loadu_si128((const __m128i *)(a + i)), _mm_loadu_si128((const __m128i *)(b + i)))) != 0xffff)
            return 0;
    for (; i + 4 <= n; i += 4) {
        DWORD x, y;
        memcpy(&x, a + i, 4);
        memcpy(&y, b + i, 4);
        if (x != y) return 0;
    }
    for (; i < n; i++) if (a[i] != b[i]) return 0;
    return 1;
}
/* The original block, byte at a time (check mode and tests). */
static void weld_ref(const BYTE *f, DWORD *outIdx, DWORD *outBucket) {
    DWORD stride = *(const DWORD *)(*(BYTE *const *)(f + 0x34) + 0x30), sum = 0;
    for (int i = 0; i < (int)stride; i++) sum += f[0x58 + i];
    DWORD h = sum & 0x3ff, idx = *(const DWORD *)(f + 0x14);
    const WORD *slot = (const WORD *)(f + 0x4d8) + h * 8;
    const BYTE *verts = *(BYTE *const *)(f + 0x28);
    for (int s = 0; s < 8 && slot[s] != 0xffff; s++) {
        int eq = 1;
        for (DWORD b = 0; b < stride; b++)
            if (f[0x58 + b] != verts[slot[s] * stride + b]) { eq = 0; break; }
        if (eq) { idx = slot[s]; break; }
    }
    *outIdx = idx; *outBucket = h;
}
static void __cdecl weld_frame(BYTE *f) __asm__("sh3fix_weld_frame") __attribute__((used));
WELD_SSE static void __cdecl weld_frame(BYTE *f) {
    DWORD stride = *(DWORD *)(*(BYTE **)(f + 0x34) + 0x30);
    const BYTE *v = f + 0x58;
    DWORD h = weld_sum(v, (int)stride > 0 ? stride : 0) & 0x3ff, idx = *(DWORD *)(f + 0x14);
    const WORD *slot = (const WORD *)(f + 0x4d8) + h * 8;
    const BYTE *verts = *(BYTE **)(f + 0x28);
    for (int s = 0; s < 8 && slot[s] != 0xffff; s++)
        if (weld_eq(v, verts + (DWORD)slot[s] * stride, stride)) { idx = slot[s]; g_weldStats.matched++; break; }
    g_weldStats.corners++;
    if (cfg.ld_fast_weld == 2) {
        DWORD ri, rh;
        weld_ref(f, &ri, &rh);
        g_weldStats.checked++;
        if (ri != idx || rh != h) {
            if (++g_weldStats.mismatches <= 20)
                slog("FastVertexWeld check: stride %lu, vertex %lu/%lu bucket %lu/%lu (ours/game's)", stride, idx, ri, h, rh);
            idx = ri; h = rh;
        }
    }
    *(DWORD *)(f + 0x54) = stride;
    *(DWORD *)(f + 0x18) = h;
    *(DWORD *)(f + 0x10) = idx;
}
/* Jumped to from Kernel+0x1639c with the function's frame at esp; back to Kernel+0x16425. */
__attribute__((naked)) static void h_WeldStub(void) {
    __asm__ volatile (".intel_syntax noprefix\n"
                      "mov eax, esp\n"
                      "push eax\n"
                      "call sh3fix_weld_frame\n"
                      "add esp, 4\n"
                      "jmp dword ptr [sh3fix_weld_back]\n"
                      ".att_syntax\n");
}
/* The replaced block as in the 1.4b Kernel.dll of stock, GWX and OAE (position independent: relative jumps only). */
static const BYTE k_weldBlock[KERNEL_WELD_END - KERNEL_WELD] =
    "\x8b\x4c\x24\x14\x8b\x74\x24\x34\x8b\x56\x30\x89\x4c\x24\x10\x33\xc0\x33\xc9\x85\xd2\x89\x54\x24\x54\x7e\x15\x8b"
    "\xf2\x8d\xa4\x24\x00\x00\x00\x00\x0f\xb6\x54\x0c\x58\x03\xc2\x41\x3b\xce\x7c\xf4\x25\xff\x03\x00\x00\x8b\xc8\x89"
    "\x4c\x24\x18\x33\xc0\xc1\xe1\x04\x8d\x9c\x0c\xd8\x04\x00\x00\x66\x8b\x13\x66\x81\xfa\xff\xff\x74\x38\x8b\x4c\x24"
    "\x54\x0f\xb7\xfa\x8b\x54\x24\x28\x0f\xaf\xf9\x03\xfa\x8d\x74\x24\x58\x33\xd2\xf3\xa6\x74\x0b\x40\x83\xc3\x02\x83"
    "\xf8\x08\x7c\xd3\xeb\x13\x8b\x4c\x24\x18\x8d\x14\xc8\x0f\xb7\x84\x54\xd8\x04\x00\x00\x89\x44\x24\x10";
static int install_fast_weld(void) {
    const char *w = "FastVertexWeld: CreateDrawList vertex welding Kernel+0x1639c";
    BYTE *p = (BYTE *)g_kernel + KERNEL_WELD;
    /* and the code it returns to: mov ecx,[esp+0x24]; mov eax,[esp+0x10]; mov edx,[esp+0x20] */
    if (!code_has(w, KERNEL_WELD_END, "\x8b\x4c\x24\x24\x8b\x44\x24\x10\x8b\x54\x24\x20", 12)) return 0;
    BYTE jmp[5] = {0xe9};
    LONG rel = (LONG)((UINT_PTR)(void *)h_WeldStub - ((UINT_PTR)p + 5));
    memcpy(jmp + 1, &rel, 4);
    sh3fix_weld_back = (BYTE *)g_kernel + KERNEL_WELD_END;
    if (!readable(p, sizeof k_weldBlock) || memcmp(p, k_weldBlock, sizeof k_weldBlock)) {
        slog("%s: code at %p not recognised, left alone", w, (void *)p);
        return 0;
    }
    return patch_checked(w, p, k_weldBlock, jmp, sizeof jmp);
}

/* ---------- install and report ---------- */
/* Extra bytes inside a function that must match too (absolute addresses: Kernel at its ImageBase). */
static int code_has(const char *what, UINT_PTR rva, const void *bytes, size_t n) {
    const BYTE *p = (const BYTE *)g_kernel + rva;
    if (readable(p, n) && !memcmp(p, bytes, n)) return 1;
    slog("%s: code at %p not recognised, left alone", what, (const void *)p);
    return 0;
}
void install_loadfast_hooks(void) {
    if (!g_kernel) return;
    if (cfg.ld_fast_mesh) {
        const char *w = "FastMeshOptimizer: vertex-cache optimiser Kernel+0x15ac0";
        /* sub esp,0x10; mov ecx,[esp+0x18]; push ebx; push esi; push edi; mov edi,eax; mov eax,0x55555556 ... call 0x100159a0;
           its globals: mov [0x100775f4],esi; mov [0x10068668],ebx */
        int ok = code_has(w, KERNEL_VC_OPT + 0x109, "\x89\x35\xf4\x75\x07\x10\x89\x1d\x68\x86\x06\x10", 12) &&
                 code_has(w, KERNEL_VC_OPT + 0x189, "\x83\xc8\xff\xb9\x10\x00\x00\x00\xbf\x10\x72\x07\x10", 13) &&
                 hook_checked(w, (BYTE *)g_kernel + KERNEL_VC_OPT, "\x83\xec\x10\x8b\x4c\x24\x18\x53\x56\x57\x8b\xf8\xb8\x56\x55\x55\x55", 17,
                              0x1fa, "\xe8\xe1\xfc\xff\xff", 5, (void *)h_VcOptStub, &sh3fix_vcopt_orig);
        slog("FastMeshOptimizer: %s", ok ? (cfg.ld_fast_mesh == 2 ? "check mode (both run, the game's result kept)" : "on") : "off");
    }
    if (cfg.ld_fast_upload) {
        const char *w1 = "FastTextureUpload: TGA RLE row reader Kernel+0x1bd90";
        /* sub esp,0xc; mov ecx,[esp+0x18]; imul ecx,[esp+0x1c]; xor edx,edx ... add esp,0xc; ret; malloc/_msize/counter */
        int a = code_has(w1, KERNEL_TGA_RLE_ROW + 0xd0, "\xff\x15\x34\x81\x04\x10\x8b\xf8\x57\xff\x15\xa4\x80\x04\x10\x8b\x0d\x18\x75\x07\x10", 21) &&
                hook_checked(w1, (BYTE *)g_kernel + KERNEL_TGA_RLE_ROW, "\x83\xec\x0c\x8b\x4c\x24\x18\x0f\xaf\x4c\x24\x1c\x33\xd2", 14,
                             0x1ba, "\x83\xc4\x0c\xc3", 4, (void *)h_TgaRle, &o_TgaRle);
        const char *w2 = "FastTextureUpload: pixel writer Kernel+0x1b6f0";
        /* sub esp,0x4c; push ebx; mov ebx,[esp+0x54]; mov eax,[ebx]; push ebp; mov ebp,[esp+0x5c] ... pop ebp; xor eax,eax;
           pop ebx; add esp,0x4c; ret; the DataFormat size table mov ebx,[ebx*4+0x10056488] */
        int b = code_has(w2, KERNEL_WRITE_PIXELS + 0x351, "\x8b\x1c\x9d\x88\x64\x05\x10", 7) &&
                hook_checked(w2, (BYTE *)g_kernel + KERNEL_WRITE_PIXELS, "\x83\xec\x4c\x53\x8b\x5c\x24\x54\x8b\x03\x55\x8b\x6c\x24\x5c", 15,
                             0x389, "\x5d\x33\xc0\x5b\x83\xc4\x4c\xc3", 8, (void *)h_WritePx, &o_WritePx);
        if (b) memcpy(g_pxDataBytes, (const void *)(g_kernel + KERNEL_DATA_BYTES), sizeof g_pxDataBytes);
        slog("FastTextureUpload: TGA reader %s, pixel writer %s", a ? "on" : "off", b ? "on" : "off");
    }
    if (cfg.ld_fast_weld) {
        int ok = install_fast_weld();
        slog("FastVertexWeld: %s", ok ? (cfg.ld_fast_weld == 2 ? "check mode (both run, the game's result kept)" : "on") : "off");
    }
}
void loadfast_report(void) {
    double ms = 1000.0 / (double)g_qpf.QuadPart;
    if (g_vcStats.meshes)
        slog("FastMeshOptimizer: %u meshes, %.0f k faces, %.0f ms", g_vcStats.meshes, g_vcStats.faces / 1000.0, g_vcStats.qpc * ms);
    if (cfg.ld_fast_mesh == 2 && g_vcStats.checked)
        slog("FastMeshOptimizer check: %u of %u meshes differed from the game's", g_vcStats.mismatches, g_vcStats.checked);
    if (g_upStats.rows || g_upStats.writes)
        slog("FastTextureUpload: %u TGA RLE rows in %.0f ms; %u levels (%.1f M pixels) written in %.0f ms; %u left to the game's code",
             g_upStats.rows, g_upStats.qpcRle * ms, g_upStats.writes, g_upStats.pixels / 1e6, g_upStats.qpcWrite * ms, g_upStats.fallbacks);
    if (g_weldStats.corners)
        slog("FastVertexWeld: %.1f M face corners, %.1f M shared an earlier vertex", g_weldStats.corners / 1e6, g_weldStats.matched / 1e6);
    if (cfg.ld_fast_weld == 2 && g_weldStats.checked)
        slog("FastVertexWeld check: %u of %u corners differed from the game's", g_weldStats.mismatches, g_weldStats.checked);
    memset(&g_vcStats, 0, sizeof g_vcStats);
    memset(&g_upStats, 0, sizeof g_upStats);
    memset(&g_weldStats, 0, sizeof g_weldStats);
}
