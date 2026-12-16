// ex.c - [System] D3D9Ex: run the game on a Direct3D 9Ex device and create its managed-pool resources in the
// default pool instead (todos/d3d9ex-default-pool.md, Phase 2; facts in docs/d3d9ex.md).
// Why: D3D9 keeps a system-memory copy of every managed resource inside the game's 32-bit address space. A 9Ex device
// has no managed pool (CreateTexture/CreateVertexBuffer with D3DPOOL_MANAGED fail), so:
//  - device.c creates the game's device (and only that one) from a new IDirect3D9Ex object of the same runtime
//    (Direct3DCreate9Ex), so it is a 9Ex device. Other devices (the intro's DirectShow renderer) stay plain.
//  - the device's CreateTexture/CreateCubeTexture/CreateVolumeTexture/CreateVertexBuffer/CreateIndexBuffer hooks turn
//    D3DPOOL_MANAGED into D3DPOOL_DEFAULT. Textures also get D3DUSAGE_DYNAMIC, because the game locks them to fill
//    them and only dynamic default-pool textures can be locked. Buffers stay static (default VB/IB can be locked).
//  - Present/TestCooperativeLevel: the 9Ex success codes S_PRESENT_OCCLUDED/S_PRESENT_MODE_CHANGED become D3D_OK
//    (the game only knows D3D_OK and the lost-device errors).
// First version: dynamic textures are mapped into the process by the driver, so this removes the buffers' managed
// copies but not the textures' (docs/d3d9ex.md "Address space per pool"); Phase 3 replaces the dynamic textures
// with static ones filled through a staging texture.
// Windows' d3d9.dll only.
#include "sh3fix.h"

#ifndef S_PRESENT_MODE_CHANGED
#define S_PRESENT_MODE_CHANGED MAKE_D3DSTATUS(2167)
#endif
#ifndef S_PRESENT_OCCLUDED
#define S_PRESENT_OCCLUDED MAKE_D3DSTATUS(2168)
#endif

int g_exDevice;
enum { EXK_TEX, EXK_CUBE, EXK_VOL, EXK_VB, EXK_IB, EXK_N };
static const char *const k_exKind[EXK_N] = {"texture", "cube texture", "volume texture", "vertex buffer", "index buffer"};
static volatile LONG g_exMoved[EXK_N], g_exStatic, g_exFailed, g_exPresentMapped;
static unsigned long long g_exBytes[EXK_N];   /* approximate size of the moved resources (top level x 4/3 for mips) */

/* Pool change for one creation. Returns 1 when it changes it. */
static int ex_map(int texture, DWORD *usage, D3DPOOL *pool) {
    if (*pool != D3DPOOL_MANAGED) return 0;
    *pool = D3DPOOL_DEFAULT;
    if (texture) *usage |= D3DUSAGE_DYNAMIC;
    return 1;
}

static unsigned ex_bpp(D3DFORMAT f) {   /* bits per pixel, for the size estimate only */
    switch ((DWORD)f) {
    case D3DFMT_DXT1: return 4;
    case D3DFMT_DXT2: case D3DFMT_DXT3: case D3DFMT_DXT4: case D3DFMT_DXT5: case D3DFMT_A8: case D3DFMT_L8:
    case D3DFMT_P8: case D3DFMT_A4L4: return 8;
    case D3DFMT_R5G6B5: case D3DFMT_X1R5G5B5: case D3DFMT_A1R5G5B5: case D3DFMT_A4R4G4B4: case D3DFMT_A8L8:
    case D3DFMT_L16: case D3DFMT_V8U8: return 16;
    case D3DFMT_A16B16G16R16: case D3DFMT_A16B16G16R16F: case D3DFMT_G32R32F: return 64;
    case D3DFMT_A32B32G32R32F: return 128;
    default: return 32;
    }
}
static void ex_count(int kind, unsigned long long bytes, int levels) {
    InterlockedIncrement(&g_exMoved[kind]);
    if (levels != 1) bytes += bytes / 3;
    EnterCriticalSection(&g_lock); g_exBytes[kind] += bytes; LeaveCriticalSection(&g_lock);
}
static void ex_fail(int kind, HRESULT hr, HRESULT hr2, UINT w, UINT h, DWORD usage, DWORD fmt) {
    static LONG n;
    if (InterlockedIncrement(&n) <= 20)
        slog("D3D9Ex: %s %ux%u usage 0x%lx format 0x%lx: default pool%s 0x%lx%s", k_exKind[kind], w, h, usage, fmt,
             kind <= EXK_VOL ? " + dynamic" : "", hr,
             FAILED(hr2) ? ", failed without dynamic too" : ", created without dynamic (can't be locked)");
}

static HRESULT (WINAPI *o_ExCreateTexture)(IDirect3DDevice9 *, UINT, UINT, UINT, DWORD, D3DFORMAT, D3DPOOL, IDirect3DTexture9 **, HANDLE *);

/* ---------- static default textures filled through staging (D3D9Ex=1, Phase 3) ----------
   A managed texture becomes a static default texture T (no address space: docs/d3d9ex.md). The game's locks on T
   (texture LockRect, or LockRect on one of its level surfaces) are served from a system-memory copy S with the
   same size, levels and format; each unlock after a write uploads that level's locked area to T with UpdateSurface.
   T reports D3DPOOL_MANAGED (GetLevelDesc, surface GetDesc), so Kernel and its static D3DX keep locking it.
   S is freed once the last level has been written (Kernel's loader writes level 0, then D3DX's filter or Sh3Fix's
   FastTextureCompression writes levels 1..n in order, reading level n-1 from S while writing n; lock census in
   docs/d3d9ex.md), at the end of every loading session, and when T is released. Locking T again after that
   gets a fresh S (contents undefined: the census found no reader outside loading) and keeps it for good
   ("persistent": the few textures written during play, Bink video and an animated V8U8 texture). */
#define EXT_CAP 32768                        /* power of two; ~2800 textures in a heavy mission */
#define EXT_OPEN 64                          /* locks open at the same time */
typedef struct {
    IDirect3DTexture9 *t, *s;                /* the game's static default texture, its staging copy (or NULL) */
    UINT w, h; D3DFORMAT fmt;
    WORD levels; BYTE persistent, freed;     /* freed: S was freed once (a new S makes it persistent) */
    DWORD written;                           /* levels written since S was created */
    DWORD hashed;                            /* [Memory] ShareDuplicateTextures: levels whose content is in hash */
    BYTE hashBad;                            /* a partial or repeated write: no content hash for this texture */
    BYTE inShare;                            /* in memory.c's table of shared textures */
    DWORD hash[4];                           /* sum of the per-level content hashes (memory.c) */
} ExTex;
typedef struct { IDirect3DTexture9 *t; UINT level; DWORD flags; int hasRect; RECT r; const BYTE *bits; INT pitch; } ExOpen;
int g_exHash;                                /* memory.c: hash every level written through a staging copy */
static ExTex *g_ext;                         /* open-addressing table keyed by t, backward-shift deletes */
static LONG g_extN;
static ExOpen g_extOpen[EXT_OPEN];
static int g_extOpenN;
static CRITICAL_SECTION g_extCs;
static INIT_ONCE g_extInit = INIT_ONCE_STATIC_INIT;
static struct { LONG tex, stagings, freedLast, freedSweep, freedRelease, persistent, uploads, failed;
                unsigned long long liveBytes, peakBytes; } g_exs;
static HRESULT (WINAPI *o_ExTexLock)(IDirect3DTexture9 *, UINT, D3DLOCKED_RECT *, const RECT *, DWORD);
static HRESULT (WINAPI *o_ExTexUnlock)(IDirect3DTexture9 *, UINT);
static HRESULT (WINAPI *o_ExTexLevelDesc)(IDirect3DTexture9 *, UINT, D3DSURFACE_DESC *);
static ULONG (WINAPI *o_ExTexRelease)(IDirect3DTexture9 *);
static HRESULT (WINAPI *o_ExSurfLock)(IDirect3DSurface9 *, D3DLOCKED_RECT *, const RECT *, DWORD);
static HRESULT (WINAPI *o_ExSurfUnlock)(IDirect3DSurface9 *);
static HRESULT (WINAPI *o_ExSurfDesc)(IDirect3DSurface9 *, D3DSURFACE_DESC *);
static UINT_PTR g_rtLo, g_rtHi;              /* the d3d9 runtime's image: its own calls get the real answers */
static int ex_runtime_call(void *ra) { return (UINT_PTR)ra >= g_rtLo && (UINT_PTR)ra < g_rtHi; }
static const GUID k_IID_Tex9 = {0x85c31227, 0x3de5, 0x4f00, {0x9b, 0x3a, 0xf1, 0x1a, 0xc3, 0x8c, 0x18, 0xb5}};

static BOOL CALLBACK ext_init_once(INIT_ONCE *o, void *p, void **c) {
    (void)o; (void)p; (void)c;
    InitializeCriticalSection(&g_extCs);
    g_ext = (ExTex *)VirtualAlloc(NULL, EXT_CAP * sizeof *g_ext, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    return TRUE;
}
static void ext_init(void) { InitOnceExecuteOnce(&g_extInit, ext_init_once, NULL, NULL); }
static UINT ext_slot(const void *t) { return (UINT)(((UINT_PTR)t >> 4) * 2654435761u) & (EXT_CAP - 1); }
static ExTex *ext_find(const void *t) {      /* caller holds g_extCs */
    if (!g_ext || !t) return NULL;
    for (UINT i = ext_slot(t);; i = (i + 1) & (EXT_CAP - 1)) {
        if (!g_ext[i].t) return NULL;
        if (g_ext[i].t == t) return &g_ext[i];
    }
}
static unsigned long long ext_bytes(const ExTex *e) {
    unsigned long long b = (unsigned long long)e->w * e->h * ex_bpp(e->fmt) / 8;
    return e->levels > 1 ? b + b / 3 : b;
}
static void ext_free_staging(ExTex *e, LONG *counter) {
    if (!e->s) return;
    e->s->lpVtbl->Release(e->s);
    e->s = NULL; e->freed = 1; e->written = 0;
    g_exs.liveBytes -= ext_bytes(e);
    InterlockedIncrement(counter);
}
static void ext_remove(ExTex *e) {          /* frees S; backward-shift delete keeps the probe chains intact */
    ext_free_staging(e, &g_exs.freedRelease);
    UINT i = (UINT)(e - g_ext), j = i;
    for (;;) {
        g_ext[i].t = NULL;
        for (;;) {
            j = (j + 1) & (EXT_CAP - 1);
            if (!g_ext[j].t) { InterlockedDecrement(&g_extN); return; }
            UINT k = ext_slot(g_ext[j].t);
            if (i <= j ? (i < k && k <= j) : (i < k || k <= j)) continue;   /* home between i and j: stays */
            break;
        }
        g_ext[i] = g_ext[j];
        i = j;
    }
}
static ExTex *ext_add(IDirect3DTexture9 *t, UINT w, UINT h, D3DFORMAT f) {
    ext_init();
    if (!g_ext) return NULL;
    EnterCriticalSection(&g_extCs);
    ExTex *e = ext_find(t);
    if (e) ext_remove(e);                    /* address reused: the old texture is gone (its last Release missed) */
    if (g_extN >= EXT_CAP * 3 / 4) { LeaveCriticalSection(&g_extCs); return NULL; }
    UINT i = ext_slot(t);
    while (g_ext[i].t) i = (i + 1) & (EXT_CAP - 1);
    e = &g_ext[i];
    memset(e, 0, sizeof *e);
    e->t = t; e->w = w; e->h = h; e->fmt = f; e->levels = (WORD)t->lpVtbl->GetLevelCount(t);
    InterlockedIncrement(&g_extN);
    LeaveCriticalSection(&g_extCs);
    return e;
}
static ExOpen *ext_open_find(const void *t, UINT level) {
    for (int i = 0; i < g_extOpenN; i++) if (g_extOpen[i].t == t && g_extOpen[i].level == level) return &g_extOpen[i];
    return NULL;
}
static int ext_open_any(const void *t) {
    for (int i = 0; i < g_extOpenN; i++) if (g_extOpen[i].t == t) return 1;
    return 0;
}

/* Lock level `level` of a table texture: through its staging copy. Caller holds g_extCs. */
static HRESULT ext_lock(ExTex *e, UINT level, D3DLOCKED_RECT *lr, const RECT *r, DWORD flags) {
    if (level >= e->levels || !lr || ext_open_find(e->t, level) || g_extOpenN >= EXT_OPEN) return D3DERR_INVALIDCALL;
    if (!e->s) {
        HRESULT hr = o_ExCreateTexture(g_dev, e->w, e->h, e->levels, 0, e->fmt, D3DPOOL_SYSTEMMEM, &e->s, NULL);
        if (FAILED(hr) || !e->s) {
            e->s = NULL;
            if (InterlockedIncrement(&g_exs.failed) <= 20)
                slog("D3D9Ex: staging copy %ux%u format 0x%lx failed 0x%lx", e->w, e->h, (DWORD)e->fmt, hr);
            return hr == D3D_OK ? E_OUTOFMEMORY : hr;
        }
        InterlockedIncrement(&g_exs.stagings);
        g_exs.liveBytes += ext_bytes(e);
        if (g_exs.liveBytes > g_exs.peakBytes) g_exs.peakBytes = g_exs.liveBytes;
        if (e->freed && !e->persistent) {
            e->persistent = 1;
            if (InterlockedIncrement(&g_exs.persistent) <= 20)
                slog("D3D9Ex: texture %p %ux%u format 0x%lx locked again after its upload: staging copy kept from now on", (void *)e->t,
                     e->w, e->h, (DWORD)e->fmt);
        }
    }
    HRESULT hr = e->s->lpVtbl->LockRect(e->s, level, lr, r, flags & (D3DLOCK_READONLY | D3DLOCK_NOSYSLOCK | D3DLOCK_NO_DIRTY_UPDATE));
    if (SUCCEEDED(hr)) {
        ExOpen *o = &g_extOpen[g_extOpenN++];
        o->t = e->t; o->level = level; o->flags = flags; o->hasRect = r != NULL;
        o->bits = (const BYTE *)lr->pBits; o->pitch = lr->Pitch;
        if (r) o->r = *r;
    }
    return hr;
}
/* Unlock: upload the written area, free S after the last level. Caller holds g_extCs. */
static HRESULT ext_unlock(ExTex *e, UINT level) {
    ExOpen *o = ext_open_find(e->t, level);
    if (!o || !e->s) return D3DERR_INVALIDCALL;
    ExOpen op = *o;
    *o = g_extOpen[--g_extOpenN];
    RECT r = op.r;
    UINT lw = e->w >> level, lh = e->h >> level;
    if (!lw) lw = 1;
    if (!lh) lh = 1;
    if (g_exHash && !(op.flags & D3DLOCK_READONLY) && !e->hashBad) {
        /* content hash of the level while S is still locked: only whole-level writes, each level once */
        int full = !op.hasRect || (r.left <= 0 && r.top <= 0 && (UINT)r.right >= lw && (UINT)r.bottom >= lh);
        if (!full || (e->hashed >> level & 1) || !op.bits) e->hashBad = 1;
        else { mem_hash_level(op.bits, op.pitch, lw, lh, e->fmt, level, e->hash); e->hashed |= 1u << level; }
    }
    HRESULT hr = e->s->lpVtbl->UnlockRect(e->s, level);
    if (!(op.flags & D3DLOCK_READONLY)) {
        IDirect3DSurface9 *ss = NULL, *ts = NULL;
        e->s->lpVtbl->GetSurfaceLevel(e->s, level, &ss);
        e->t->lpVtbl->GetSurfaceLevel(e->t, level, &ts);
        POINT p = {r.left, r.top};
        int whole = !op.hasRect || (r.left <= 0 && r.top <= 0 && (UINT)r.right >= lw && (UINT)r.bottom >= lh) || lw < 4 || lh < 4;
        HRESULT uh = ss && ts ? g_dev->lpVtbl->UpdateSurface(g_dev, ss, whole ? NULL : &r, ts, whole ? NULL : &p) : E_FAIL;
        if (FAILED(uh) && InterlockedIncrement(&g_exs.failed) <= 20)
            slog("D3D9Ex: upload of level %u of %ux%u format 0x%lx failed 0x%lx", level, e->w, e->h, (DWORD)e->fmt, uh);
        else g_exs.uploads++;
        if (ss) ss->lpVtbl->Release(ss);
        if (ts) ts->lpVtbl->Release(ts);
        e->written |= 1u << level;
    }
    /* done with S once the last level is written and nothing is locked (D3DX may still hold level n-1 for reading) */
    if (!e->persistent && e->s && (e->written >> (e->levels - 1) & 1) && !ext_open_any(e->t))
        ext_free_staging(e, &g_exs.freedLast);
    return hr;
}
/* The table texture whose level surface this is, and the level. Caller holds g_extCs. */
static ExTex *ext_of_surface(IDirect3DSurface9 *s, UINT *level) {
    IDirect3DTexture9 *c = NULL;
    if (FAILED(s->lpVtbl->GetContainer(s, &k_IID_Tex9, (void **)&c)) || !c) return NULL;
    ExTex *e = ext_find(c);
    c->lpVtbl->Release(c);
    if (!e) return NULL;
    for (UINT i = 0; i < e->levels; i++) {
        IDirect3DSurface9 *l = NULL;
        if (SUCCEEDED(e->t->lpVtbl->GetSurfaceLevel(e->t, i, &l)) && l) {
            l->lpVtbl->Release(l);
            if (l == s) { *level = i; return e; }
        }
    }
    return NULL;
}

static HRESULT ext_tex_lock(IDirect3DTexture9 *t, UINT level, D3DLOCKED_RECT *lr, const RECT *r, DWORD flags, void *ra);
static HRESULT ext_tex_unlock(IDirect3DTexture9 *t, UINT level, void *ra);
static HRESULT ext_surf_lock(IDirect3DSurface9 *s, D3DLOCKED_RECT *lr, const RECT *r, DWORD flags, void *ra);
static HRESULT ext_surf_unlock(IDirect3DSurface9 *s, void *ra);
/* The hooks measure (memory.c, [Memory] Owners) and pass on with the caller's return address. */
static HRESULT WINAPI h_ExTexLock(IDirect3DTexture9 *t, UINT level, D3DLOCKED_RECT *lr, const RECT *r, DWORD flags) {
    LONGLONG m = mem_track_begin();
    HRESULT hr = ext_tex_lock(t, level, lr, r, flags, __builtin_return_address(0));
    mem_track_end(MT_TEX_LOCK, m);
    return hr;
}
static HRESULT WINAPI h_ExTexUnlock(IDirect3DTexture9 *t, UINT level) {
    LONGLONG m = mem_track_begin();
    HRESULT hr = ext_tex_unlock(t, level, __builtin_return_address(0));
    mem_track_end(MT_TEX_UNLOCK, m);
    return hr;
}
static HRESULT WINAPI h_ExSurfLock(IDirect3DSurface9 *s, D3DLOCKED_RECT *lr, const RECT *r, DWORD flags) {
    LONGLONG m = mem_track_begin();
    HRESULT hr = ext_surf_lock(s, lr, r, flags, __builtin_return_address(0));
    mem_track_end(MT_TEX_LOCK, m);
    return hr;
}
static HRESULT WINAPI h_ExSurfUnlock(IDirect3DSurface9 *s) {
    LONGLONG m = mem_track_begin();
    HRESULT hr = ext_surf_unlock(s, __builtin_return_address(0));
    mem_track_end(MT_TEX_UNLOCK, m);
    return hr;
}
static HRESULT ext_tex_lock(IDirect3DTexture9 *t, UINT level, D3DLOCKED_RECT *lr, const RECT *r, DWORD flags, void *ra) {
    if (!g_extN || ex_runtime_call(ra)) return o_ExTexLock(t, level, lr, r, flags);
    EnterCriticalSection(&g_extCs);
    ExTex *e = ext_find(t);
    if (!e) { LeaveCriticalSection(&g_extCs); return o_ExTexLock(t, level, lr, r, flags); }
    HRESULT hr = ext_lock(e, level, lr, r, flags);
    LeaveCriticalSection(&g_extCs);
    return hr;
}
static HRESULT ext_tex_unlock(IDirect3DTexture9 *t, UINT level, void *ra) {
    if (!g_extN || ex_runtime_call(ra)) return o_ExTexUnlock(t, level);
    EnterCriticalSection(&g_extCs);
    ExTex *e = ext_find(t);
    if (!e) { LeaveCriticalSection(&g_extCs); return o_ExTexUnlock(t, level); }
    HRESULT hr = ext_unlock(e, level);
    LeaveCriticalSection(&g_extCs);
    return hr;
}
static HRESULT ext_surf_lock(IDirect3DSurface9 *s, D3DLOCKED_RECT *lr, const RECT *r, DWORD flags, void *ra) {
    if (!g_extN || ex_runtime_call(ra)) return o_ExSurfLock(s, lr, r, flags);
    EnterCriticalSection(&g_extCs);
    UINT level = 0;
    ExTex *e = ext_of_surface(s, &level);
    if (!e) { LeaveCriticalSection(&g_extCs); return o_ExSurfLock(s, lr, r, flags); }
    HRESULT hr = ext_lock(e, level, lr, r, flags);
    LeaveCriticalSection(&g_extCs);
    return hr;
}
static HRESULT ext_surf_unlock(IDirect3DSurface9 *s, void *ra) {
    if (!g_extN || ex_runtime_call(ra)) return o_ExSurfUnlock(s);
    EnterCriticalSection(&g_extCs);
    UINT level = 0;
    ExTex *e = ext_of_surface(s, &level);
    if (!e) { LeaveCriticalSection(&g_extCs); return o_ExSurfUnlock(s); }
    HRESULT hr = ext_unlock(e, level);
    LeaveCriticalSection(&g_extCs);
    return hr;
}
static HRESULT WINAPI h_ExTexLevelDesc(IDirect3DTexture9 *t, UINT level, D3DSURFACE_DESC *d) {
    HRESULT hr = o_ExTexLevelDesc(t, level, d);
    if (SUCCEEDED(hr) && d && g_extN && d->Pool == D3DPOOL_DEFAULT && !ex_runtime_call(__builtin_return_address(0))) {
        EnterCriticalSection(&g_extCs);
        if (ext_find(t)) d->Pool = D3DPOOL_MANAGED;
        LeaveCriticalSection(&g_extCs);
    }
    return hr;
}
static HRESULT WINAPI h_ExSurfDesc(IDirect3DSurface9 *s, D3DSURFACE_DESC *d) {
    HRESULT hr = o_ExSurfDesc(s, d);
    if (SUCCEEDED(hr) && d && g_extN && d->Pool == D3DPOOL_DEFAULT && !(d->Usage & (D3DUSAGE_RENDERTARGET | D3DUSAGE_DEPTHSTENCIL)) &&
        !ex_runtime_call(__builtin_return_address(0))) {
        EnterCriticalSection(&g_extCs);
        IDirect3DTexture9 *c = NULL;
        if (SUCCEEDED(s->lpVtbl->GetContainer(s, &k_IID_Tex9, (void **)&c)) && c) {
            if (ext_find(c)) d->Pool = D3DPOOL_MANAGED;
            c->lpVtbl->Release(c);
        }
        LeaveCriticalSection(&g_extCs);
    }
    return hr;
}
static ULONG WINAPI h_ExTexRelease(IDirect3DTexture9 *t) {
    ULONG r = o_ExTexRelease(t);
    if (r == 0 && g_extN) {
        DWORD hash[4]; int shared = 0;
        EnterCriticalSection(&g_extCs);
        ExTex *e = ext_find(t);
        if (e) {
            if (e->inShare) { shared = 1; memcpy(hash, e->hash, sizeof hash); }
            ext_remove(e);
        }
        LeaveCriticalSection(&g_extCs);
        if (shared) mem_texture_gone(t, hash);
    }
    return r;
}
/* memory.c: this texture is now in its share table (its final Release reports back through mem_texture_gone) */
void ex_tex_mark_shared(IDirect3DTexture9 *t) {
    if (!g_ext || !t) return;
    EnterCriticalSection(&g_extCs);
    ExTex *e = ext_find(t);
    if (e) e->inShare = 1;
    LeaveCriticalSection(&g_extCs);
}

/* memory.c: the content hash of a static default texture whose every level was written whole, once, through its
   staging copy (and never again after the upload). 0 when there is none. */
int ex_tex_digest(IDirect3DTexture9 *t, ExDigest *d) {
    int ok = 0;
    if (!g_ext || !t) return 0;
    EnterCriticalSection(&g_extCs);
    ExTex *e = ext_find(t);
    if (e && !e->hashBad && !e->persistent && e->levels && e->levels <= 32 &&
        e->hashed == (e->levels == 32 ? 0xffffffffu : (1u << e->levels) - 1)) {
        d->w = e->w; d->h = e->h; d->fmt = e->fmt; d->levels = e->levels;
        memcpy(d->hash, e->hash, sizeof d->hash);
        d->bytes = ext_bytes(e);
        ok = 1;
    }
    LeaveCriticalSection(&g_extCs);
    return ok;
}
/* memory.c: was this texture locked again after its upload (a texture the game writes during play)? */
int ex_tex_rewritten(IDirect3DTexture9 *t) {
    int r = 0;
    if (!g_ext || !t) return 0;
    EnterCriticalSection(&g_extCs);
    ExTex *e = ext_find(t);
    r = e && (e->persistent || e->hashBad);
    LeaveCriticalSection(&g_extCs);
    return r;
}

/* loading.c, after every loading session: free the staging copies still held (textures not written to the last
   level), apart from the persistent ones and those locked right now. */
void ex_load_done(void) {
    if (!g_extN) return;
    EnterCriticalSection(&g_extCs);
    for (UINT i = 0; i < EXT_CAP; i++)
        if (g_ext[i].t && g_ext[i].s && !g_ext[i].persistent && !ext_open_any(g_ext[i].t)) ext_free_staging(&g_ext[i], &g_exs.freedSweep);
    LeaveCriticalSection(&g_extCs);
}

/* D3D9Ex=1: a managed texture that can become a static default texture (not autogen-mipmapped, no other usage) */
static int ext_wanted(DWORD usage, D3DPOOL pool) {
    return cfg.d3d9ex == 1 && pool == D3DPOOL_MANAGED && !(usage & ~(DWORD)D3DUSAGE_WRITEONLY);
}

static HRESULT ext_create_texture(IDirect3DDevice9 *dev, UINT w, UINT h, UINT lv, DWORD use, D3DFORMAT f, D3DPOOL pool,
                                  IDirect3DTexture9 **out, HANDLE *sh);
static HRESULT WINAPI h_ExCreateTexture(IDirect3DDevice9 *dev, UINT w, UINT h, UINT lv, DWORD use, D3DFORMAT f, D3DPOOL pool,
                                        IDirect3DTexture9 **out, HANDLE *sh) {
    LONGLONG m = mem_track_begin();
    HRESULT hr = ext_create_texture(dev, w, h, lv, use, f, pool, out, sh);
    mem_track_end(MT_TEX_CREATE, m);
    return hr;
}
static HRESULT ext_create_texture(IDirect3DDevice9 *dev, UINT w, UINT h, UINT lv, DWORD use, D3DFORMAT f, D3DPOOL pool,
                                  IDirect3DTexture9 **out, HANDLE *sh) {
    DWORD u = use; D3DPOOL p = pool;
    if (dev == g_dev && g_exDevice && ext_wanted(use, pool) && o_ExTexLock && out) {
        HRESULT hr = o_ExCreateTexture(dev, w, h, lv, 0, f, D3DPOOL_DEFAULT, out, sh);
        if (SUCCEEDED(hr) && *out) {
            if (ext_add(*out, w, h, f)) { InterlockedIncrement(&g_exs.tex); ex_count(EXK_TEX, (unsigned long long)w * h * ex_bpp(f) / 8, (int)lv); return hr; }
            (*out)->lpVtbl->Release(*out); *out = NULL;   /* table full: the dynamic way below */
        }
    }
    if (dev != g_dev || !g_exDevice || !ex_map(1, &u, &p)) return o_ExCreateTexture(dev, w, h, lv, use, f, pool, out, sh);
    HRESULT hr = o_ExCreateTexture(dev, w, h, lv, u, f, p, out, sh);
    if (FAILED(hr)) {   /* format without dynamic support: a static default texture is better than none */
        HRESULT hr2 = o_ExCreateTexture(dev, w, h, lv, use, f, p, out, sh);
        ex_fail(EXK_TEX, hr, hr2, w, h, use, (DWORD)f);
        InterlockedIncrement(FAILED(hr2) ? &g_exFailed : &g_exStatic);
        return hr2;
    }
    ex_count(EXK_TEX, (unsigned long long)w * h * ex_bpp(f) / 8, (int)lv);
    return hr;
}
static HRESULT (WINAPI *o_ExCreateVolume)(IDirect3DDevice9 *, UINT, UINT, UINT, UINT, DWORD, D3DFORMAT, D3DPOOL, IDirect3DVolumeTexture9 **, HANDLE *);
static HRESULT WINAPI h_ExCreateVolume(IDirect3DDevice9 *dev, UINT w, UINT h, UINT d, UINT lv, DWORD use, D3DFORMAT f, D3DPOOL pool,
                                       IDirect3DVolumeTexture9 **out, HANDLE *sh) {
    DWORD u = use; D3DPOOL p = pool;
    if (dev != g_dev || !g_exDevice || !ex_map(1, &u, &p)) return o_ExCreateVolume(dev, w, h, d, lv, use, f, pool, out, sh);
    HRESULT hr = o_ExCreateVolume(dev, w, h, d, lv, u, f, p, out, sh);
    if (FAILED(hr)) {
        HRESULT hr2 = o_ExCreateVolume(dev, w, h, d, lv, use, f, p, out, sh);
        ex_fail(EXK_VOL, hr, hr2, w, h, use, (DWORD)f);
        InterlockedIncrement(FAILED(hr2) ? &g_exFailed : &g_exStatic);
        return hr2;
    }
    ex_count(EXK_VOL, (unsigned long long)w * h * d * ex_bpp(f) / 8, (int)lv);
    return hr;
}
static HRESULT (WINAPI *o_ExCreateCube)(IDirect3DDevice9 *, UINT, UINT, DWORD, D3DFORMAT, D3DPOOL, IDirect3DCubeTexture9 **, HANDLE *);
static HRESULT WINAPI h_ExCreateCube(IDirect3DDevice9 *dev, UINT e, UINT lv, DWORD use, D3DFORMAT f, D3DPOOL pool,
                                     IDirect3DCubeTexture9 **out, HANDLE *sh) {
    DWORD u = use; D3DPOOL p = pool;
    if (dev != g_dev || !g_exDevice || !ex_map(1, &u, &p)) return o_ExCreateCube(dev, e, lv, use, f, pool, out, sh);
    HRESULT hr = o_ExCreateCube(dev, e, lv, u, f, p, out, sh);
    if (FAILED(hr)) {
        HRESULT hr2 = o_ExCreateCube(dev, e, lv, use, f, p, out, sh);
        ex_fail(EXK_CUBE, hr, hr2, e, e, use, (DWORD)f);
        InterlockedIncrement(FAILED(hr2) ? &g_exFailed : &g_exStatic);
        return hr2;
    }
    ex_count(EXK_CUBE, 6ull * e * e * ex_bpp(f) / 8, (int)lv);
    return hr;
}
static HRESULT (WINAPI *o_ExCreateVB)(IDirect3DDevice9 *, UINT, DWORD, DWORD, D3DPOOL, IDirect3DVertexBuffer9 **, HANDLE *);
static HRESULT WINAPI h_ExCreateVB(IDirect3DDevice9 *dev, UINT len, DWORD use, DWORD fvf, D3DPOOL pool, IDirect3DVertexBuffer9 **out, HANDLE *sh) {
    DWORD u = use; D3DPOOL p = pool;
    LONGLONG m = mem_track_begin();
    HRESULT hr;
    if (dev != g_dev || !g_exDevice || !ex_map(0, &u, &p)) hr = o_ExCreateVB(dev, len, use, fvf, pool, out, sh);
    else {
        hr = o_ExCreateVB(dev, len, u, fvf, p, out, sh);
        if (FAILED(hr)) { ex_fail(EXK_VB, hr, hr, len, 1, use, fvf); InterlockedIncrement(&g_exFailed); }
        else ex_count(EXK_VB, len, 1);
    }
    mem_track_end(MT_VB_CREATE, m);
    return hr;
}
static HRESULT (WINAPI *o_ExCreateIB)(IDirect3DDevice9 *, UINT, DWORD, D3DFORMAT, D3DPOOL, IDirect3DIndexBuffer9 **, HANDLE *);
static HRESULT WINAPI h_ExCreateIB(IDirect3DDevice9 *dev, UINT len, DWORD use, D3DFORMAT f, D3DPOOL pool, IDirect3DIndexBuffer9 **out, HANDLE *sh) {
    DWORD u = use; D3DPOOL p = pool;
    LONGLONG m = mem_track_begin();
    HRESULT hr;
    if (dev != g_dev || !g_exDevice || !ex_map(0, &u, &p)) hr = o_ExCreateIB(dev, len, use, f, pool, out, sh);
    else {
        hr = o_ExCreateIB(dev, len, u, f, p, out, sh);
        if (FAILED(hr)) { ex_fail(EXK_IB, hr, hr, len, 1, use, (DWORD)f); InterlockedIncrement(&g_exFailed); }
        else ex_count(EXK_IB, len, 1);
    }
    mem_track_end(MT_IB_CREATE, m);
    return hr;
}

/* [Memory] Owners: buffer Lock/Unlock, measured only (the private memory the driver commits when a buffer is filled). */
static HRESULT (WINAPI *o_ExVbLock)(IDirect3DVertexBuffer9 *, UINT, UINT, void **, DWORD);
static HRESULT (WINAPI *o_ExVbUnlock)(IDirect3DVertexBuffer9 *);
static HRESULT (WINAPI *o_ExIbLock)(IDirect3DIndexBuffer9 *, UINT, UINT, void **, DWORD);
static HRESULT (WINAPI *o_ExIbUnlock)(IDirect3DIndexBuffer9 *);
static HRESULT WINAPI h_ExVbLock(IDirect3DVertexBuffer9 *b, UINT o, UINT n, void **p, DWORD f) {
    LONGLONG m = mem_track_begin();
    HRESULT hr = o_ExVbLock(b, o, n, p, f);
    mem_track_end(MT_VB_LOCK, m);
    return hr;
}
static HRESULT WINAPI h_ExVbUnlock(IDirect3DVertexBuffer9 *b) {
    LONGLONG m = mem_track_begin();
    HRESULT hr = o_ExVbUnlock(b);
    mem_track_end(MT_VB_UNLOCK, m);
    return hr;
}
static HRESULT WINAPI h_ExIbLock(IDirect3DIndexBuffer9 *b, UINT o, UINT n, void **p, DWORD f) {
    LONGLONG m = mem_track_begin();
    HRESULT hr = o_ExIbLock(b, o, n, p, f);
    mem_track_end(MT_IB_LOCK, m);
    return hr;
}
static HRESULT WINAPI h_ExIbUnlock(IDirect3DIndexBuffer9 *b) {
    LONGLONG m = mem_track_begin();
    HRESULT hr = o_ExIbUnlock(b);
    mem_track_end(MT_IB_UNLOCK, m);
    return hr;
}
/* Method code taken from probe buffers (default pool, as the game's buffers under D3D9Ex). */
static void ex_hook_buffer_locks(IDirect3DDevice9 *dev) {
    IDirect3DVertexBuffer9 *vb = NULL; IDirect3DIndexBuffer9 *ib = NULL;
    if (FAILED(dev->lpVtbl->CreateVertexBuffer(dev, 64, D3DUSAGE_WRITEONLY, 0, D3DPOOL_DEFAULT, &vb, NULL)) || !vb ||
        FAILED(dev->lpVtbl->CreateIndexBuffer(dev, 64, D3DUSAGE_WRITEONLY, D3DFMT_INDEX16, D3DPOOL_DEFAULT, &ib, NULL)) || !ib) {
        slog("[Memory] Owners: no probe buffers, buffer locks not measured");
        if (vb) vb->lpVtbl->Release(vb);
        return;
    }
    void **vv = *(void ***)vb, **iv = *(void ***)ib;
    MH_STATUS s[4] = {MH_CreateHook(vv[11], (void *)h_ExVbLock, (void **)&o_ExVbLock),
                      MH_CreateHook(vv[12], (void *)h_ExVbUnlock, (void **)&o_ExVbUnlock),
                      MH_CreateHook(iv[11], (void *)h_ExIbLock, (void **)&o_ExIbLock),
                      MH_CreateHook(iv[12], (void *)h_ExIbUnlock, (void **)&o_ExIbUnlock)};
    vb->lpVtbl->Release(vb); ib->lpVtbl->Release(ib);
    slog("[Memory] Owners: buffer lock hooks %s %s %s %s, enable %s", MH_StatusToString(s[0]), MH_StatusToString(s[1]),
         MH_StatusToString(s[2]), MH_StatusToString(s[3]), MH_StatusToString(MH_EnableHook(MH_ALL_HOOKS)));
}

HRESULT ex_present_result(HRESULT hr) {
    if (hr == S_PRESENT_OCCLUDED || hr == S_PRESENT_MODE_CHANGED) {
        if (InterlockedIncrement(&g_exPresentMapped) == 1)
            slog("D3D9Ex: Present/TestCooperativeLevel returned 0x%lx (%s), passed on as D3D_OK", hr,
                 hr == S_PRESENT_OCCLUDED ? "S_PRESENT_OCCLUDED" : "S_PRESENT_MODE_CHANGED");
        return D3D_OK;
    }
    return hr;
}
static HRESULT (WINAPI *o_ExTestCoop)(IDirect3DDevice9 *);
static HRESULT WINAPI h_ExTestCoop(IDirect3DDevice9 *dev) {
    HRESULT hr = o_ExTestCoop(dev);
    return dev == g_dev && g_exDevice ? ex_present_result(hr) : hr;
}

static const GUID k_IID_Dev9Ex = {0xb18b10ce, 0x2649, 0x405a, {0x87, 0x0f, 0x95, 0xf7, 0x77, 0xd4, 0x31, 0x3a}};

/* D3D9Ex=1: hook the lock, unlock, description and Release methods of static default textures and their level
   surfaces (code taken from a probe texture; all formats share it). Without them, textures go the dynamic way. */
static void ex_hook_staging(IDirect3DDevice9 *dev) {
    IDirect3DTexture9 *t = NULL; IDirect3DSurface9 *sf = NULL;
    if (FAILED(dev->lpVtbl->CreateTexture(dev, 4, 4, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &t, NULL)) || !t ||
        FAILED(t->lpVtbl->GetSurfaceLevel(t, 0, &sf)) || !sf) {
        slog("D3D9Ex: no probe texture: textures stay dynamic");
        if (t) t->lpVtbl->Release(t);
        return;
    }
    void **tv = *(void ***)t, **sv = *(void ***)sf;
    sf->lpVtbl->Release(sf); t->lpVtbl->Release(t);
    /* d3d9's own methods (UpdateSurface, StretchRect, ...) check pools and lock through these same methods */
    HMODULE rt = NULL;
    GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)tv[19], &rt);
    if (rt) {
        const IMAGE_NT_HEADERS *nt = (const IMAGE_NT_HEADERS *)((BYTE *)rt + ((const IMAGE_DOS_HEADER *)rt)->e_lfanew);
        g_rtLo = (UINT_PTR)rt; g_rtHi = g_rtLo + nt->OptionalHeader.SizeOfImage;
    }
    ext_init();
    MH_STATUS s[7] = {
        MH_CreateHook(tv[19], (void *)h_ExTexLock, (void **)&o_ExTexLock),
        MH_CreateHook(tv[20], (void *)h_ExTexUnlock, (void **)&o_ExTexUnlock),
        MH_CreateHook(tv[17], (void *)h_ExTexLevelDesc, (void **)&o_ExTexLevelDesc),
        MH_CreateHook(tv[2], (void *)h_ExTexRelease, (void **)&o_ExTexRelease),
        MH_CreateHook(sv[13], (void *)h_ExSurfLock, (void **)&o_ExSurfLock),
        MH_CreateHook(sv[14], (void *)h_ExSurfUnlock, (void **)&o_ExSurfUnlock),
        MH_CreateHook(sv[12], (void *)h_ExSurfDesc, (void **)&o_ExSurfDesc)};
    int ok = 0;
    for (int i = 0; i < 7; i++) ok += s[i] == MH_OK;
    if (ok != 7 || !g_ext) {   /* all or nothing: a half-hooked redirect would lose texture data */
        slog("D3D9Ex: staging hooks %d/7 (%s): textures stay dynamic", ok, MH_StatusToString(s[0]));
        void *targets[7] = {tv[19], tv[20], tv[17], tv[2], sv[13], sv[14], sv[12]};
        for (int i = 0; i < 7; i++) if (s[i] == MH_OK) MH_RemoveHook(targets[i]);
        o_ExTexLock = NULL;
        return;
    }
    slog("D3D9Ex: staging hooks 7/7, enable %s: managed textures become static default textures filled through a "
         "system-memory copy", MH_StatusToString(MH_EnableHook(MH_ALL_HOOKS)));
}

/* device.c's CreateDevice, for each game device. The method code is shared by all 9Ex devices: hooked once. */
void ex_device_created(IDirect3DDevice9 *dev, void **vt) {
    if (!cfg.d3d9ex) return;
    void *x = NULL;
    g_exDevice = SUCCEEDED(IDirect3DDevice9_QueryInterface(dev, &k_IID_Dev9Ex, &x)) && x;
    if (x) ((IUnknown *)x)->lpVtbl->Release((IUnknown *)x);
    slog("D3D9Ex: the game's device %s", g_exDevice ? "is a 9Ex device: managed textures and buffers go to the default pool"
                                                      : "is not a 9Ex device: pools unchanged");
    if (!g_exDevice) slog("D3D9Ex:   creating the device from an IDirect3D9Ex object gave no 9Ex device; see the D3D9Ex lines above");
    if (!g_exDevice || o_ExCreateTexture) return;
    MH_STATUS s[6] = {
        MH_CreateHook(vt[23], (void *)h_ExCreateTexture, (void **)&o_ExCreateTexture),
        MH_CreateHook(vt[24], (void *)h_ExCreateVolume, (void **)&o_ExCreateVolume),
        MH_CreateHook(vt[25], (void *)h_ExCreateCube, (void **)&o_ExCreateCube),
        MH_CreateHook(vt[26], (void *)h_ExCreateVB, (void **)&o_ExCreateVB),
        MH_CreateHook(vt[27], (void *)h_ExCreateIB, (void **)&o_ExCreateIB),
        MH_CreateHook(vt[3], (void *)h_ExTestCoop, (void **)&o_ExTestCoop)};
    int ok = 0;
    for (int i = 0; i < 6; i++) ok += s[i] == MH_OK;
    slog("D3D9Ex: resource creation hooks %d/6 (%s), enable %s", ok, MH_StatusToString(s[0]), MH_StatusToString(MH_EnableHook(MH_ALL_HOOKS)));
    if (cfg.d3d9ex == 1) ex_hook_staging(dev);
    if (g_memTrack) ex_hook_buffer_locks(dev);
}

/* One line after every load and at exit. */
void ex_report(void) {
    if (!cfg.d3d9ex || !g_exDevice) return;
    unsigned long long tex, buf;
    EnterCriticalSection(&g_lock);
    tex = g_exBytes[EXK_TEX] + g_exBytes[EXK_CUBE] + g_exBytes[EXK_VOL]; buf = g_exBytes[EXK_VB] + g_exBytes[EXK_IB];
    LeaveCriticalSection(&g_lock);
    slog("D3D9Ex: created in the default pool instead of managed so far: %ld textures, %ld cube, %ld volume (~%llu MB), "
         "%ld vertex buffers, %ld index buffers (~%llu MB); %ld textures without dynamic, %ld failed; %ld Present codes mapped",
         g_exMoved[EXK_TEX], g_exMoved[EXK_CUBE], g_exMoved[EXK_VOL], tex >> 20, g_exMoved[EXK_VB], g_exMoved[EXK_IB], buf >> 20,
         g_exStatic, g_exFailed, g_exPresentMapped);
    if (cfg.d3d9ex == 1 && o_ExTexLock) {
        EnterCriticalSection(&g_extCs);
        unsigned long long live = g_exs.liveBytes, peak = g_exs.peakBytes;
        LONG n = g_extN;
        LeaveCriticalSection(&g_extCs);
        slog("D3D9Ex: static textures %ld created, %ld live; staging copies %ld made, freed %ld after the last level, %ld at load end, "
             "%ld with their texture; live ~%llu MB (peak ~%llu MB), %ld kept for textures written during play; %ld uploads, %ld failures",
             g_exs.tex, n, g_exs.stagings, g_exs.freedLast, g_exs.freedSweep, g_exs.freedRelease, live >> 20, peak >> 20,
             g_exs.persistent, g_exs.uploads, g_exs.failed);
    }
}
