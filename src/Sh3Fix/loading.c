// loading.c - faster loading ([Loading]): loading-screen frame limit and no CPU texture compression.
// Measured with sh3diag in GWX-KC (docs/loading.md): game start -> menu 20.5 s -> 7.0 s, menu -> mission 16.9 s -> 4.8 s,
// memory use unchanged.
#include "sh3fix.h"

/* ---------- loading-screen frame limit ([Loading] LoadScreenMaxFps) ----------
   The loading screens (sh3.exe 0x00493020 / 0x00493450) present 50-100 times a second while the game loads, and
   every present waits for the GPU (D3D9 runtime throttling inside Present). Their presents are recognised by the
   return address of sh3.exe's call to Kernel's BufferSwap on the stack (call [0x0051d580] at SH3_LOADSCREEN_CALL1/2).
   Presents that come sooner than 1/LoadScreenMaxFps s after the last shown one are skipped (D3D_OK, nothing shown). */
static const BYTE k_bufferSwapCall[6] = {0xff, 0x15, 0x80, 0xd5, 0x51, 0x00};   /* call dword ptr [0x0051d580] */
static const UINT_PTR k_ldRet[2] = {SH3_LOADSCREEN_CALL1 + 6, SH3_LOADSCREEN_CALL2 + 6};
static int g_ldCheck = -1;            /* call sites: -1 not checked yet, 0 don't match (limit off), 1 match */
static LONGLONG g_ldLast;             /* QPC of the last shown loading-screen present (0 = none yet) */
static unsigned g_ldShown, g_ldSkipped;

/* Is one of vals[0..n) on the stack between sp and top (at most 64 KB)? */
static int stack_has(const UINT_PTR *sp, const UINT_PTR *top, const UINT_PTR *vals, int n) {
    if (top > sp + 16384) top = sp + 16384;
    for (; sp < top; sp++)
        for (int i = 0; i < n; i++) if (*sp == vals[i]) return 1;
    return 0;
}

static int loadscreen_sites_ok(void) {
    const BYTE *a = (const BYTE *)SH3_LOADSCREEN_CALL1, *b = (const BYTE *)SH3_LOADSCREEN_CALL2;
    return readable(a, 6) && readable(b, 6) && !memcmp(a, k_bufferSwapCall, 6) && !memcmp(b, k_bufferSwapCall, 6);
}

void loading_binding_report(void);
static void fast_dxt_report(void);
/* Core of the decision, separate from the stack scan so it can be tested. */
static int loading_skip_at(int loading, LONGLONG now) {
    g_memInLoad = loading;   /* memory.c measures D3D calls only during loads */
    if (!loading) {
        if (g_ldShown || g_ldSkipped) {
            slog("loading screen done: %u frames shown, %u skipped (LoadScreenMaxFps %d)", g_ldShown, g_ldSkipped, cfg.ld_max_fps);
            g_ldShown = g_ldSkipped = 0;
            loading_binding_report();
            fast_dxt_report();
            log_memory("after load");
            mem_report("after load");
            ex_load_done();
            ex_report();
        }
        return 0;
    }
    LONGLONG interval = g_qpf.QuadPart / cfg.ld_max_fps;
    if (g_ldLast && now >= g_ldLast && now - g_ldLast < interval) { g_ldSkipped++; return 1; }
    g_ldLast = now; g_ldShown++;
    return 0;
}

/* Called at the start of the game device's Present: 1 = skip this present. */
int loading_skip_present(void) {
    if (cfg.ld_max_fps <= 0) return 0;
    if (g_ldCheck < 0) {
        g_ldCheck = loadscreen_sites_ok();
        slog("loading screen frame limit %d fps: %s", cfg.ld_max_fps,
             g_ldCheck ? "on" : "off (sh3.exe's loading-screen BufferSwap calls are not at 0x004930fb/0x00493544)");
    }
    if (!g_ldCheck) return 0;
    const UINT_PTR *sp = (const UINT_PTR *)__builtin_frame_address(0);
    const UINT_PTR *top = (const UINT_PTR *)((NT_TIB *)NtCurrentTeb())->StackBase;
    LARGE_INTEGER now; QueryPerformanceCounter(&now);
    return loading_skip_at(stack_has(sp, top, k_ldRet, 2), now.QuadPart);
}

/* ---------- fast late binding ([Loading] FastLateBinding) ----------
   Kernel's sRuntimeInstance::SolveLateBindings(bool one) walks the pending bind list and looks each target up by
   ID: GlobalFind (deep search of the sObject, sGeometry, sMaterial and sRuntimeInstance global lists) or
   FindByID(scope, lo, hi, 0) (flat walk of the bind's scope list). Unresolved binds stay and are searched again on
   the next call, so the museum load spent 38 of 52 s here (5153 calls x ~350 pending binds, ~3.5k resolved;
   docs/loading.md). Here, inside a SolveLateBindings(false) call, those lookups are answered from an ID index:
   - global: built by walking the four lists in GlobalFind's order with the game's own sub-object traversal
     (node vtable +0x10 SweepSubObjects with our visitor), keeping the first node per (lo, hi) = the node the
     original pre-order search returns first;
   - scoped: per scope list head, the flat list, first node per ID.
   The index is thrown away at every SolveLateBindings call and whenever an exported sRuntimeInstance constructor,
   copy constructor or destructor runs (counter stubs). That is NOT enough to keep it exact: Kernel inlines the
   destructor into its derived classes, so most deletions go unseen and the index can hold freed objects (this
   crashed OAE missions: docs/sh3fix.md items 38-39). So with FastLateBinding=1 the index only answers "not found";
   every hit is confirmed with the game's own lookup (see lb_disagree). Lookups with a zero ID part, one-entry calls
   (Bind) and the first few lookups of a call go to the original code. */
typedef struct { UINT_PTR head; DWORD lo, hi; void *node; DWORD gen; } IdEnt;
static IdEnt *g_idx;
static DWORD g_idxCap, g_idxUsed, g_idxGen = 1;
static int g_idxBroken;                  /* out of memory: original lookups from now on */
static int g_idxGlobal;                  /* global part built in this generation */
static UINT_PTR g_idxHeads[256];         /* scope heads built in this generation */
static int g_idxNHeads;
static LONG g_idxEpochAt;                /* object epoch when the index generation started */
volatile LONG g_objEpoch __asm__("sh3fix_obj_epoch");   /* bumped by the ctor/dtor stubs */
static int g_slbIndexing;                /* inside SolveLateBindings(false) */
static unsigned g_slbLookups;
static void **g_globalLists[4];
static struct { unsigned calls, indexed, hits, rebuilds, mismatches, staleHits, missChecks, wrongMisses; } g_lbStats;
static void idx_invalidate(void);
static unsigned g_lbMisses;              /* index misses since start (for sampling) */
#define LB_MISS_SAMPLE 256               /* every 256th index miss is checked with the game's own lookup */
/* FastLateBinding=1: the index is only trusted to say "not found". Kernel inlines the sRuntimeInstance destructor
   into its derived classes (1 call of the exported one, 19 copies of its code), so our epoch stubs don't see most
   deletions and the index can hold freed objects. Every index hit is therefore confirmed with the game's own lookup,
   whose answer is returned; a sample of the misses is checked too. Disagreements are logged and drop the index. */
static void lb_disagree(const char *what, void *idx, void *orig, UINT_PTR head, DWORD lo, DWORD hi) {
    if (g_lbStats.staleHits + g_lbStats.wrongMisses <= 50)
        slog("FastLateBinding: %s, %s %08lx:%08lx index %p, game %p (lookup %u of this call)", what,
             head ? "FindByID" : "GlobalFind", lo, hi, idx, orig, g_slbLookups);
    idx_invalidate();
    g_lbStats.rebuilds++;
}
/* FastLateBinding=2 (check mode): every index answer is compared with the original lookup, which is returned. */
static void *lb_check(void *idx, void *orig, UINT_PTR head, DWORD lo, DWORD hi) {
    if (idx != orig && ++g_lbStats.mismatches <= 50)
        slog("FastLateBinding check: %s %08lx:%08lx index %p, game %p (lookup %u of this call, epoch %ld)",
             head ? "FindByID" : "GlobalFind", lo, hi, idx, orig, g_slbLookups, (long)g_objEpoch);
    return orig;
}

static DWORD idx_hash(UINT_PTR h, DWORD lo, DWORD hi) {
    DWORD x = (DWORD)h * 0x9e3779b1u ^ lo * 0x85ebca6bu ^ hi * 0xc2b2ae35u;
    return x ^ (x >> 15);
}
static void idx_invalidate(void) {
    g_idxGen++; g_idxUsed = 0; g_idxGlobal = 0; g_idxNHeads = 0;
    g_idxEpochAt = g_objEpoch;
}
static IdEnt *idx_slot(IdEnt *tab, DWORD cap, UINT_PTR head, DWORD lo, DWORD hi, int *found) {
    DWORD i = idx_hash(head, lo, hi) & (cap - 1);
    for (;; i = (i + 1) & (cap - 1)) {
        IdEnt *e = &tab[i];
        if (e->gen != g_idxGen) { *found = 0; return e; }
        if (e->head == head && e->lo == lo && e->hi == hi) { *found = 1; return e; }
    }
}
static int idx_grow(void) {
    DWORD cap = g_idxCap ? g_idxCap * 2 : 65536;
    IdEnt *t = (IdEnt *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, cap * sizeof(IdEnt));
    if (!t) { g_idxBroken = 1; slog("FastLateBinding: out of memory for %lu entries, off", cap); return 0; }
    for (DWORD i = 0; i < g_idxCap; i++)
        if (g_idx[i].gen == g_idxGen) { int f; *idx_slot(t, cap, g_idx[i].head, g_idx[i].lo, g_idx[i].hi, &f) = g_idx[i]; }
    if (g_idx) HeapFree(GetProcessHeap(), 0, g_idx);
    g_idx = t; g_idxCap = cap;
    return 1;
}
static void idx_put(UINT_PTR head, DWORD lo, DWORD hi, void *node) {
    if (!lo || !hi || g_idxBroken) return;                 /* only exact IDs are looked up through the index */
    if ((g_idxUsed + 1) * 2 > g_idxCap && !idx_grow()) return;
    int found;
    IdEnt *e = idx_slot(g_idx, g_idxCap, head, lo, hi, &found);
    if (found) return;                                      /* keep the first node in search order */
    e->head = head; e->lo = lo; e->hi = hi; e->node = node; e->gen = g_idxGen;
    g_idxUsed++;
}
static void *idx_get(UINT_PTR head, DWORD lo, DWORD hi) {
    if (!g_idxCap) return NULL;
    int found;
    IdEnt *e = idx_slot(g_idx, g_idxCap, head, lo, hi, &found);
    return found ? e->node : NULL;
}

/* Visitor for the game's sub-object traversal: Kernel calls visitor->vtable[3] (+0xc) as
   Message(int, sRuntimeInstance *node, int) (thiscall, ret 0xc) for each sub-object; returning 0 continues. */
typedef void *(__thiscall *SweepFn)(void *node, void *visitor, unsigned p);
static int __fastcall visit_msg(void *self, void *edx, int a, BYTE *node, int b);
static void *g_visitVt[8] = {0, 0, 0, (void *)visit_msg, 0, 0, 0, 0};
static void *g_visitor[1] = {g_visitVt};
static int __fastcall visit_msg(void *self, void *edx, int a, BYTE *node, int b) {
    (void)edx; (void)a; (void)b;
    idx_put(0, FIELD(node, 0xc, DWORD), FIELD(node, 0x10, DWORD), node);
    ((SweepFn)(*(void ***)node)[4])(node, self, 0);          /* recurse: vtable +0x10 SweepSubObjects */
    return 0;
}
static void idx_check_epoch(void) {
    if (g_objEpoch != g_idxEpochAt) { idx_invalidate(); g_lbStats.rebuilds++; }
}
static void idx_build_global(void) {
    for (int l = 0; l < 4; l++)
        for (BYTE *n = g_globalLists[l] ? (BYTE *)*g_globalLists[l] : NULL; n && !g_idxBroken; n = FIELD(n, 4, BYTE *))
            visit_msg(g_visitor, NULL, 0, n, 0);
    g_idxGlobal = 1;
}
static int idx_build_scope(BYTE *head) {
    for (int i = 0; i < g_idxNHeads; i++) if (g_idxHeads[i] == (UINT_PTR)head) return 1;
    if (g_idxNHeads >= 256) return 0;
    for (BYTE *n = head; n && !g_idxBroken; n = FIELD(n, 4, BYTE *))
        idx_put((UINT_PTR)head, FIELD(n, 0xc, DWORD), FIELD(n, 0x10, DWORD), n);
    g_idxHeads[g_idxNHeads++] = (UINT_PTR)head;
    return !g_idxBroken;
}

static void (__cdecl *o_SolveLateBindings)(BYTE);
static void __cdecl h_SolveLateBindings(BYTE one) {
    int save = g_slbIndexing;
    g_slbIndexing = !one && !g_idxBroken;
    g_slbLookups = 0;
    g_lbStats.calls++;
    idx_invalidate();
    o_SolveLateBindings(one);
    idx_invalidate();
    g_slbIndexing = save;
}
#define SLB_MIN_LOOKUPS 8   /* index only calls with more lookups than this (building costs one walk) */
static void *(__cdecl *o_GlobalFind)(DWORD *);
static void *__cdecl h_GlobalFind(DWORD *id) {
    if (!g_slbIndexing || !id || !id[0] || !id[1] || ++g_slbLookups <= SLB_MIN_LOOKUPS) return o_GlobalFind(id);
    idx_check_epoch();
    if (!g_idxGlobal) idx_build_global();
    if (g_idxBroken) return o_GlobalFind(id);
    g_lbStats.indexed++;
    void *r = idx_get(0, id[0], id[1]);
    if (r) g_lbStats.hits++;
    if (cfg.ld_fast_binding == 2) return lb_check(r, o_GlobalFind(id), 0, id[0], id[1]);
    if (r) {                                                   /* confirm: the index may hold a freed object */
        void *o = o_GlobalFind(id);
        if (o != r) { g_lbStats.staleHits++; lb_disagree("stale index hit", r, o, 0, id[0], id[1]); }
        return o;
    }
    if (++g_lbMisses % LB_MISS_SAMPLE == 0) {
        void *o = o_GlobalFind(id);
        g_lbStats.missChecks++;
        if (o) { g_lbStats.wrongMisses++; lb_disagree("object missing from the index", NULL, o, 0, id[0], id[1]); }
        return o;
    }
    return NULL;
}
static void *(__thiscall *o_FindByID)(void *, DWORD, DWORD, BYTE);
static void *__fastcall h_FindByID(BYTE *head, void *edx, DWORD lo, DWORD hi, BYTE deep) {
    (void)edx;
    if (!g_slbIndexing || deep || !head || !lo || !hi || ++g_slbLookups <= SLB_MIN_LOOKUPS)
        return o_FindByID(head, lo, hi, deep);
    idx_check_epoch();
    if (!idx_build_scope(head)) return o_FindByID(head, lo, hi, deep);
    g_lbStats.indexed++;
    void *r = idx_get((UINT_PTR)head, lo, hi);
    if (r) g_lbStats.hits++;
    if (cfg.ld_fast_binding == 2) return lb_check(r, o_FindByID(head, lo, hi, deep), (UINT_PTR)head, lo, hi);
    if (r) {
        void *o = o_FindByID(head, lo, hi, deep);
        if (o != r) { g_lbStats.staleHits++; lb_disagree("stale index hit", r, o, (UINT_PTR)head, lo, hi); }
        return o;
    }
    if (++g_lbMisses % LB_MISS_SAMPLE == 0) {
        void *o = o_FindByID(head, lo, hi, deep);
        g_lbStats.missChecks++;
        if (o) { g_lbStats.wrongMisses++; lb_disagree("object missing from the index", NULL, o, (UINT_PTR)head, lo, hi); }
        return o;
    }
    return NULL;
}
/* sRuntimeInstance constructor/destructor: only bump the object epoch, then continue into the original with every
   register untouched (Kernel is built with whole-program optimisation; see src/CLAUDE.md). */
void *sh3fix_ctor_orig __asm__("sh3fix_ctor_orig");
void *sh3fix_dtor_orig __asm__("sh3fix_dtor_orig");
void *sh3fix_cctor_orig __asm__("sh3fix_cctor_orig");
__attribute__((naked)) static void h_RtCtorStub(void) {
    __asm__ volatile (".intel_syntax noprefix\n"
                      "lock inc dword ptr [sh3fix_obj_epoch]\n"
                      "jmp dword ptr [sh3fix_ctor_orig]\n"
                      ".att_syntax\n");
}
__attribute__((naked)) static void h_RtCopyCtorStub(void) {   /* copy constructor, used by several .act plugins */
    __asm__ volatile (".intel_syntax noprefix\n"
                      "lock inc dword ptr [sh3fix_obj_epoch]\n"
                      "jmp dword ptr [sh3fix_cctor_orig]\n"
                      ".att_syntax\n");
}
__attribute__((naked)) static void h_RtDtorStub(void) {
    __asm__ volatile (".intel_syntax noprefix\n"
                      "lock inc dword ptr [sh3fix_obj_epoch]\n"
                      "jmp dword ptr [sh3fix_dtor_orig]\n"
                      ".att_syntax\n");
}
void loading_binding_report(void) {
    if (!cfg.ld_fast_binding || !g_lbStats.calls) return;
    slog("FastLateBinding: %u SolveLateBindings calls, %u lookups from the index (%u found), %u rebuilds after object changes, index %lu entries",
         g_lbStats.calls, g_lbStats.indexed, g_lbStats.hits, g_lbStats.rebuilds, g_idxCap);
    if (cfg.ld_fast_binding == 1)
        slog("FastLateBinding: %u hits confirmed by the game's lookup, %u of them stale; %u misses sampled, %u wrong",
             g_lbStats.hits, g_lbStats.staleHits, g_lbStats.missChecks, g_lbStats.wrongMisses);
    if (cfg.ld_fast_binding == 2) slog("FastLateBinding check: %u of %u index answers differed from the game's", g_lbStats.mismatches, g_lbStats.indexed);
    memset(&g_lbStats, 0, sizeof g_lbStats);
}
static int install_texture_formats(void);
static void install_fast_dxt(void);
void install_loading_hooks(void) {
    if (!install_texture_formats()) install_fast_dxt();   /* with the 32-bit formats nothing is compressed any more */
    if (!cfg.ld_fast_binding) return;
    HMODULE k = (HMODULE)g_kernel;
    static const char *lists[4] = {"?globallist@sObject@@2PAU1@A", "?globallist@sGeometry@@2PAU1@A",
                                   "?globallist@sMaterial@@2PAU1@A", "?globallist@sRuntimeInstance@@2PAU1@A"};
    for (int i = 0; i < 4; i++) g_globalLists[i] = k ? (void **)GetProcAddress(k, lists[i]) : NULL;
    if (!k || !g_globalLists[0] || !g_globalLists[1] || !g_globalLists[2] || !g_globalLists[3]) {
        slog("FastLateBinding: Kernel.dll exports not found, off");
        return;
    }
    MH_STATUS a = hook_export(k, "?SolveLateBindings@sRuntimeInstance@@SAX_N@Z", (void *)h_SolveLateBindings, &o_SolveLateBindings);
    MH_STATUS b = hook_export(k, "?GlobalFind@@YAPAUsRuntimeInstance@@PAI@Z", (void *)h_GlobalFind, &o_GlobalFind);
    MH_STATUS c = hook_export(k, "?FindByID@sRuntimeInstance@@QAEPAU1@IIE@Z", (void *)h_FindByID, &o_FindByID);
    MH_STATUS d = hook_export(k, "??0sRuntimeInstance@@QAE@PAPAU0@@Z", (void *)h_RtCtorStub, &sh3fix_ctor_orig);
    MH_STATUS e = hook_export(k, "??1sRuntimeInstance@@UAE@XZ", (void *)h_RtDtorStub, &sh3fix_dtor_orig);
    MH_STATUS f = hook_export(k, "??0sRuntimeInstance@@QAE@AAU0@@Z", (void *)h_RtCopyCtorStub, &sh3fix_cctor_orig);
    slog("FastLateBinding hooks: SolveLateBindings %s, GlobalFind %s, FindByID %s, ctor %s, copy ctor %s, dtor %s",
         MH_StatusToString(a), MH_StatusToString(b), MH_StatusToString(c), MH_StatusToString(d), MH_StatusToString(f), MH_StatusToString(e));
    if (a != MH_OK || b != MH_OK || c != MH_OK || d != MH_OK || e != MH_OK || f != MH_OK) {
        /* all or nothing: without the epoch stubs the index could go stale */
        MH_RemoveHook((void *)GetProcAddress(k, "?SolveLateBindings@sRuntimeInstance@@SAX_N@Z"));
        g_idxBroken = 1;
        slog("FastLateBinding: off");
    }
}

/* ---------- no CPU texture compression ([Loading] NoTextureCompression) ----------
   Kernel's texture loader (0x10019910) compresses most textures to DXT with Kernel's statically linked D3DX at every
   load, which was half of the loading time. It takes the D3D format from a table (KERNEL_TEX_FORMATS): two rows of 22
   formats, row 0 = uncompressed, row 1 = the DXT format used when the texture asks for compression (bit 0x80 of its
   format byte) and sTextureManager::bGenericCompression is set. Clearing that flag would also switch on the loader's
   fallback for cards without DXT, which halves every compressed-requested texture over 127 pixels per side (OAE's
   1920x1080 pause-menu picture showed vertical stripes from it). So the flag stays set and row 1 gets 32-bit
   uncompressed formats: no encoder, and no colour loss. (Row 0's own formats, used at first, are 2005-era 16-bit ones:
   A4R4G4B4 for the DXT3/DXT5 classes posterised OAE's ship textures into blue/orange steps.) Colour classes get
   A8R8G8B8, A8/L8/A8L8 stay as they are, A4L4 becomes A8L8. Only formats Kernel's format chooser (0x1001b010, a switch
   with CheckDeviceFormat fallbacks) knows may be used: it returns 0 for X8R8G8B8, X1R5G5B5 and 0x1b, CreateTexture
   then fails and the loader dereferences the NULL texture (crash at Kernel+0x1a323 on start-up, 2026-12-04). 4-8x the DXT size: meant
   for use with DXVK ([System] D3D9Dll), which keeps managed copies out of the 4 GB address space. Entries 0 and 12+
   are the same in both rows or unused. */
static const DWORD k_texFmtRow0[12] = {0, 0x17, 0x17, 0x1a, 0x19, 0x1a, 0x1c, 0x32, 0x14, 0x15, 0x33, 0x34};
static const DWORD k_texFmtRow1[12] = {0x6e, D3DFMT_DXT1, D3DFMT_DXT1, D3DFMT_DXT3, D3DFMT_DXT1, D3DFMT_DXT3,
                                       D3DFMT_DXT5, D3DFMT_DXT1, D3DFMT_DXT1, D3DFMT_DXT5, D3DFMT_DXT5, D3DFMT_DXT3};
static const DWORD k_texFmtFull[12] = {0x6e, D3DFMT_A8R8G8B8, D3DFMT_A8R8G8B8, D3DFMT_A8R8G8B8, D3DFMT_A8R8G8B8,
                                       D3DFMT_A8R8G8B8, D3DFMT_A8, D3DFMT_L8, D3DFMT_A8R8G8B8, D3DFMT_A8R8G8B8,
                                       D3DFMT_A8L8, D3DFMT_A8L8};
#define TEX_FMT_ROW 22
/* Returns 1 when the table was patched (or already was), 0 when it doesn't look like Kernel's. */
static int tex_formats_patch(DWORD *t) {
    if (!readable(t, 2 * TEX_FMT_ROW * sizeof(DWORD))) return 0;
    for (int i = 1; i < 12; i++)
        if (t[i] != k_texFmtRow0[i] || (t[TEX_FMT_ROW + i] != k_texFmtRow1[i] && t[TEX_FMT_ROW + i] != k_texFmtFull[i]))
            return 0;
    for (int i = 1; i < 12; i++) t[TEX_FMT_ROW + i] = k_texFmtFull[i];
    return 1;
}
/* Returns 1 when Kernel's table now has the uncompressed formats. */
static int install_texture_formats(void) {
    if (!cfg.ld_no_tex_compression) return 0;
    if (!g_kernel) { slog("NoTextureCompression: Kernel.dll not loaded, off"); return 0; }
    if (tex_formats_patch((DWORD *)(g_kernel + KERNEL_TEX_FORMATS))) {
        slog("NoTextureCompression: Kernel's DXT formats replaced by 32-bit uncompressed ones");
        return 1;
    }
    slog("NoTextureCompression: Kernel's texture format table doesn't match, off");
    return 0;
}

/* ---------- fast DXT compression ([Loading] FastTextureCompression) ----------
   With the game's DXT formats (NoTextureCompression=0, or its table check failed), Kernel's texture loader
   (0x10019910) fills each texture level through its static D3DX: 0x1001b4c0 swizzles the pixels to A8R8G8B8 (or passes
   R8G8B8/L8/A32B32G32R32F) and calls D3DXLoadSurfaceFromMemory (KERNEL_D3DX_LOADSURF) with no palettes, the whole
   level as source rect, D3DX_FILTER_NONE and no colour key; then D3DXFilterTexture (KERNEL_D3DX_FILTERTEX, box filter)
   builds the mip levels from level 0, decoding and re-encoding each one. D3DX's DXT encoder is a slow float encoder
   (docs/loading.md). Both calls are taken over when the target is DXT1/3/5 and everything else is plain:
   - LoadSurfaceFromMemory: convert the source to BGRA, encode with dxt.c, keep the BGRA of a whole level-0 surface;
   - FilterTexture: for a 2D texture whose level 0 is the kept surface, box-filter the kept BGRA down and encode
     every lower level (from the original pixels, not from decoded DXT as D3DX does).
   Anything else goes to D3DX unchanged. Kernel loads textures on its main thread; a lock guards the kept image. */
typedef HRESULT (WINAPI *LoadSurfFn)(IDirect3DSurface9 *, const PALETTEENTRY *, const RECT *, const void *, D3DFORMAT, UINT,
                                     const PALETTEENTRY *, const RECT *, DWORD, D3DCOLOR);
typedef HRESULT (WINAPI *FilterTexFn)(IDirect3DBaseTexture9 *, const PALETTEENTRY *, UINT, DWORD);
static LoadSurfFn o_LoadSurf;
static FilterTexFn o_FilterTex;
static CRITICAL_SECTION g_dxtLock;
static struct { IDirect3DSurface9 *surf; BYTE *bgra; int w, h, alpha; } g_dxtKeep;   /* surf holds a reference */
static struct { unsigned levels, chains, mips, fallbacks; int threads; unsigned long long bytes; LONGLONG qpc; } g_dxtStats;
static int g_dxtReasons;

static int is_dxt(D3DFORMAT f) { return f == D3DFMT_DXT1 || f == D3DFMT_DXT3 || f == D3DFMT_DXT5; }
static void dxt_keep_drop(void) {
    if (g_dxtKeep.surf) IDirect3DSurface9_Release(g_dxtKeep.surf);
    free(g_dxtKeep.bgra);
    memset(&g_dxtKeep, 0, sizeof g_dxtKeep);
}
static void dxt_fallback(const char *why, D3DFORMAT src, D3DFORMAT dst, int w, int h) {
    g_dxtStats.fallbacks++;
    if (g_dxtReasons < 8) {
        g_dxtReasons++;
        slog("FastTextureCompression: left to D3DX: %s (source format %lu, target %.4s, %dx%d)", why, (unsigned long)src,
             (const char *)&dst, w, h);
    }
}
static unsigned long long dxt_size(D3DFORMAT f, int w, int h) {
    return (unsigned long long)((w + 3) / 4) * ((h + 3) / 4) * (f == D3DFMT_DXT1 ? 8 : 16);
}

/* 1 = done here, 0 = leave to D3DX. */
static int fast_load_surf(IDirect3DSurface9 *dst, const PALETTEENTRY *dpal, const RECT *drect, const void *src, D3DFORMAT sfmt,
                          UINT pitch, const PALETTEENTRY *spal, const RECT *srect, DWORD filter, D3DCOLOR key) {
    D3DSURFACE_DESC d;
    if (!dst || !src || !srect || dpal || spal || key || filter != 1 /* D3DX_FILTER_NONE */) return 0;
    if (FAILED(IDirect3DSurface9_GetDesc(dst, &d)) || !is_dxt(d.Format)) return 0;
    RECT r = {0, 0, (LONG)d.Width, (LONG)d.Height};
    if (drect) r = *drect;
    int w = r.right - r.left, h = r.bottom - r.top;
    if (w <= 0 || h <= 0 || r.left < 0 || r.top < 0 || r.right > (LONG)d.Width || r.bottom > (LONG)d.Height ||
        srect->left < 0 || srect->top < 0 || srect->right - srect->left != w || srect->bottom - srect->top != h) {
        dxt_fallback("rectangles", sfmt, d.Format, w, h); return 0;
    }
    if ((r.left & 3) || (r.top & 3) || ((r.right & 3) && r.right != (LONG)d.Width) || ((r.bottom & 3) && r.bottom != (LONG)d.Height)) {
        dxt_fallback("rectangle not on 4x4 blocks", sfmt, d.Format, w, h); return 0;
    }
    int alpha = 0;
    BYTE *bgra = dxt_to_bgra((const BYTE *)src, sfmt, (int)pitch, srect->left, srect->top, w, h, &alpha);
    if (!bgra) { dxt_fallback("source format", sfmt, d.Format, w, h); return 0; }
    int whole = r.left == 0 && r.top == 0 && r.right == (LONG)d.Width && r.bottom == (LONG)d.Height;
    D3DLOCKED_RECT lr;
    if (FAILED(IDirect3DSurface9_LockRect(dst, &lr, whole ? NULL : &r, 0))) {
        free(bgra); dxt_fallback("LockRect failed", sfmt, d.Format, w, h); return 0;
    }
    int th = dxt_encode_mt(d.Format, bgra, w * 4, w, h, (BYTE *)lr.pBits, lr.Pitch, alpha);
    if (th > g_dxtStats.threads) g_dxtStats.threads = th;
    IDirect3DSurface9_UnlockRect(dst);
    g_dxtStats.levels++;
    g_dxtStats.bytes += dxt_size(d.Format, w, h);
    dxt_keep_drop();
    if (whole) {
        IDirect3DSurface9_AddRef(dst);
        g_dxtKeep.surf = dst; g_dxtKeep.bgra = bgra; g_dxtKeep.w = w; g_dxtKeep.h = h; g_dxtKeep.alpha = alpha;
    } else free(bgra);
    return 1;
}
static HRESULT WINAPI h_LoadSurf(IDirect3DSurface9 *dst, const PALETTEENTRY *dpal, const RECT *drect, const void *src, D3DFORMAT sfmt,
                                 UINT pitch, const PALETTEENTRY *spal, const RECT *srect, DWORD filter, D3DCOLOR key) {
    LARGE_INTEGER t0, t1;
    QueryPerformanceCounter(&t0);
    EnterCriticalSection(&g_dxtLock);
    int done = fast_load_surf(dst, dpal, drect, src, sfmt, pitch, spal, srect, filter, key);
    QueryPerformanceCounter(&t1);
    if (done) g_dxtStats.qpc += t1.QuadPart - t0.QuadPart;
    LeaveCriticalSection(&g_dxtLock);
    return done ? D3D_OK : o_LoadSurf(dst, dpal, drect, src, sfmt, pitch, spal, srect, filter, key);
}

/* 1 = done here, 0 = leave to D3DX. */
static int fast_filter_tex(IDirect3DBaseTexture9 *bt, const PALETTEENTRY *pal, UINT level, DWORD filter) {
    if (!bt || pal || level || !g_dxtKeep.surf || (filter != 5 /* D3DX_FILTER_BOX */ && filter != 0xffffffffu)) return 0;
    if (IDirect3DBaseTexture9_GetType(bt) != D3DRTYPE_TEXTURE) return 0;
    IDirect3DTexture9 *tex = (IDirect3DTexture9 *)bt;
    IDirect3DSurface9 *s0 = NULL;
    if (FAILED(IDirect3DTexture9_GetSurfaceLevel(tex, 0, &s0)) || !s0) return 0;
    int mine = s0 == g_dxtKeep.surf;
    IDirect3DSurface9_Release(s0);
    if (!mine) return 0;
    DWORD n = IDirect3DTexture9_GetLevelCount(tex);
    int w = g_dxtKeep.w, h = g_dxtKeep.h;
    BYTE *cur = g_dxtKeep.bgra, *next = (BYTE *)malloc((size_t)(w > 1 ? w / 2 : 1) * (h > 1 ? h / 2 : 1) * 4 + 4);
    if (!next) return 0;
    for (DWORD l = 1; l < n; l++) {
        D3DSURFACE_DESC d;
        int nw, nh;
        dxt_box_half(cur, w, h, next, &nw, &nh);
        if (FAILED(IDirect3DTexture9_GetLevelDesc(tex, l, &d)) || !is_dxt(d.Format) || (int)d.Width != nw || (int)d.Height != nh) {
            /* only before the first level is written: afterwards finishing with D3DX would mix the two */
            if (l == 1) { free(next); dxt_fallback("mip levels", D3DFMT_A8R8G8B8, d.Format, nw, nh); return 0; }
            break;
        }
        D3DLOCKED_RECT lr;
        if (FAILED(IDirect3DTexture9_LockRect(tex, l, &lr, NULL, 0))) {
            if (l == 1) { free(next); dxt_fallback("mip LockRect failed", D3DFMT_A8R8G8B8, d.Format, nw, nh); return 0; }
            break;
        }
        int th = dxt_encode_mt(d.Format, next, nw * 4, nw, nh, (BYTE *)lr.pBits, lr.Pitch, g_dxtKeep.alpha);
        if (th > g_dxtStats.threads) g_dxtStats.threads = th;
        IDirect3DTexture9_UnlockRect(tex, l);
        g_dxtStats.mips++;
        g_dxtStats.bytes += dxt_size(d.Format, nw, nh);
        /* the two buffers swap roles: next level reads what was just written */
        BYTE *t = cur; cur = next; next = t; w = nw; h = nh;
    }
    g_dxtStats.chains++;
    /* cur/next are g_dxtKeep.bgra and our buffer in some order: free both through the keep */
    if (cur != g_dxtKeep.bgra) free(cur); else free(next);
    dxt_keep_drop();
    return 1;
}
static HRESULT WINAPI h_FilterTex(IDirect3DBaseTexture9 *bt, const PALETTEENTRY *pal, UINT level, DWORD filter) {
    LARGE_INTEGER t0, t1;
    QueryPerformanceCounter(&t0);
    EnterCriticalSection(&g_dxtLock);
    int done = fast_filter_tex(bt, pal, level, filter);
    if (!done) dxt_keep_drop();          /* D3DX filters it: the kept image is no use any more */
    QueryPerformanceCounter(&t1);
    if (done) g_dxtStats.qpc += t1.QuadPart - t0.QuadPart;
    LeaveCriticalSection(&g_dxtLock);
    return done ? D3D_OK : o_FilterTex(bt, pal, level, filter);
}

static void fast_dxt_report(void) {
    if (!o_LoadSurf) return;
    EnterCriticalSection(&g_dxtLock);
    dxt_keep_drop();
    if (g_dxtStats.levels || g_dxtStats.fallbacks)
        slog("FastTextureCompression: %u levels and %u mip levels (%u textures with mips) encoded, %.1f MB of DXT, %.0f ms (up to %d threads); %u left to D3DX",
             g_dxtStats.levels, g_dxtStats.mips, g_dxtStats.chains, g_dxtStats.bytes / 1048576.0,
             g_dxtStats.qpc * 1000.0 / (double)g_qpf.QuadPart, g_dxtStats.threads, g_dxtStats.fallbacks);
    memset(&g_dxtStats, 0, sizeof g_dxtStats);
    LeaveCriticalSection(&g_dxtLock);
}
static void install_fast_dxt(void) {
    if (!cfg.ld_fast_dxt || !g_kernel) return;
    InitializeCriticalSection(&g_dxtLock);
    /* push ebp; lea ebp,[esp-0x50]; sub esp,0xc0 ... ret 0x28 */
    int a = hook_checked("FastTextureCompression: D3DXLoadSurfaceFromMemory Kernel+0x2053b", (BYTE *)g_kernel + KERNEL_D3DX_LOADSURF,
                         "\x55\x8d\x6c\x24\xb0\x81\xec\xc0\x00\x00\x00", 11, 0xe2, "\xc2\x28\x00", 3, (void *)h_LoadSurf, &o_LoadSurf);
    /* push ebp; mov ebp,esp; sub esp,0x60; push ebx; push esi ... ret 0x10 */
    int b = a && hook_checked("FastTextureCompression: D3DXFilterTexture Kernel+0x2098a", (BYTE *)g_kernel + KERNEL_D3DX_FILTERTEX,
                              "\x55\x8b\xec\x83\xec\x60\x53\x56", 8, 0x2ed, "\xc2\x10\x00", 3, (void *)h_FilterTex, &o_FilterTex);
    if (a && !b) {                       /* level 0 alone would leave the mips to D3DX: no gain, keep it simple */
        MH_RemoveHook((BYTE *)g_kernel + KERNEL_D3DX_LOADSURF);
        o_LoadSurf = NULL;
    }
    slog("FastTextureCompression: %s", a && b ? "on" : "off (D3DX code not recognised)");
}
