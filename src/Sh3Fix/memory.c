// memory.c - [Memory]: where the game's memory goes, and ways to use less of it.
//  Owners=1                 ntdll's NtAllocateVirtualMemory/NtFreeVirtualMemory are hooked from DllMain on (also, when
//                           present, NtAllocateVirtualMemoryEx and the section map/unmap calls, Ex variants included). For each
//                           reserved region (one per 64 KB allocation base) the first return address on the stack
//                           outside ntdll, KernelBase, kernel32 and SH3Fix is kept, and whether the call came from the
//                           heap code (ntdll) or VirtualAlloc. After each load and at exit the committed private
//                           memory is summed by that owner. Regions no hook saw being made were made by the kernel
//                           (e.g. graphics driver allocations) or before SH3Fix loaded.
//  MeshData=1               Kernel's sGeometry::CreateDrawList: the CPU-side arrays (vertices, normals, faces, texture
//                           coordinates, colours) of each mesh given a draw list, and how much of them it keeps.
//  LowFragmentationHeap=1   every process heap is switched to the low-fragmentation heap (HeapCompatibilityInformation
//                           2) when the game window is created and again after each load (heaps made later).
//  CompressPlainTextures=1/2  Kernel's texture loader (Kernel+0x19910, the sTexture in EDI) makes R5G6B5 textures for
//                           the texture kinds 1 and 2 without the compression bit. Around that call the two entries of
//                           its format table (row 0) say DXT1, so the loader's own compression path
//                           (FastTextureCompression or D3DX) makes DXT1: a quarter of the size. Mipmapped textures
//                           only (3D objects; menus and fonts stay sharp, and the one-level textures the game writes
//                           during play, such as the menu video, stay 16-bit). Colour-keyed textures are left alone.
//  ShareDuplicateTextures=1 (D3D9Ex=1) ex.c hashes every texture level written through a staging copy. After the loader
//                           made a mipmapped texture, one identical to a live texture (same size, format, levels and 128-bit
//                           content hash) is replaced in the sTexture's device block by the live one (AddRef), and the
//                           new one is released. Kernel's sTexture::Release releases whichever it holds.
#include "sh3fix.h"

/* ---------- Owners: who reserved the process's private memory ---------- */
#define MO_SLOTS 65536                       /* one per 64 KB allocation base in a 4 GB address space */
enum { MOK_NONE, MOK_VALLOC, MOK_HEAP, MOK_OTHER, MOK_BEFORE, MOK_EX, MOK_MAP, MOK_NONEMAP, MOK_N };
static const char *const k_mokName[MOK_N] = {"private, made without a hooked call (kernel or driver)", "VirtualAlloc by",
                                             "heap growth for", "direct NtAllocateVirtualMemory by", "made before SH3Fix",
                                             "NtAllocateVirtualMemoryEx (VirtualAlloc2) by", "mapped view by",
                                             "mapped, made without a hooked call (kernel or driver)"};
static DWORD *g_moCaller;                    /* owner return address per allocation base */
static BYTE *g_moKind;
static UINT_PTR g_moMod[4][2];               /* ntdll, KernelBase, kernel32, SH3Fix */
static HMODULE g_moSelf;
typedef LONG (NTAPI *NtAllocFn)(HANDLE, PVOID *, ULONG_PTR, PSIZE_T, ULONG, ULONG);
typedef LONG (NTAPI *NtFreeFn)(HANDLE, PVOID *, PSIZE_T, ULONG);
typedef LONG (NTAPI *NtAllocExFn)(HANDLE, PVOID *, PSIZE_T, ULONG, ULONG, void *, ULONG);
typedef LONG (NTAPI *NtMapFn)(HANDLE, HANDLE, PVOID *, ULONG_PTR, SIZE_T, PLARGE_INTEGER, PSIZE_T, DWORD, ULONG, ULONG);
typedef LONG (NTAPI *NtMapExFn)(HANDLE, HANDLE, PVOID *, PLARGE_INTEGER, PSIZE_T, ULONG, ULONG, void *, ULONG);
typedef LONG (NTAPI *NtUnmapFn)(HANDLE, PVOID);
typedef LONG (NTAPI *NtUnmapExFn)(HANDLE, PVOID, ULONG);
static NtAllocFn o_NtAlloc;
static NtFreeFn o_NtFree;
static NtAllocExFn o_NtAllocEx;
static NtMapFn o_NtMap;
static NtMapExFn o_NtMapEx;
static NtUnmapFn o_NtUnmap;
static NtUnmapExFn o_NtUnmapEx;

static LONGLONG g_mtBase;                    /* PrivateUsage at the last report (D3D call measuring, below) */
static LONGLONG mem_private_now(void);
static int mo_in(UINT_PTR a, int m) { return a >= g_moMod[m][0] && a < g_moMod[m][1]; }
static int mo_sys(UINT_PTR a) { return mo_in(a, 0) || mo_in(a, 1) || mo_in(a, 2) || mo_in(a, 3); }
static void mo_range(HMODULE m, int i) {
    if (!m) return;
    const IMAGE_NT_HEADERS *nt = (const IMAGE_NT_HEADERS *)((BYTE *)m + ((const IMAGE_DOS_HEADER *)m)->e_lfanew);
    g_moMod[i][0] = (UINT_PTR)m; g_moMod[i][1] = (UINT_PTR)m + nt->OptionalHeader.SizeOfImage;
}
/* A region was reserved at base; ra = the return address into whoever called NtAllocateVirtualMemory. kind 0 =
   classify by ra (heap, VirtualAlloc, other), else that kind (MOK_EX, MOK_MAP). */
static void mo_note(UINT_PTR base, UINT_PTR ra, BYTE kind) {
    void *fr[24];
    USHORT n = RtlCaptureStackBackTrace(0, 24, fr, NULL);
    UINT_PTR owner = 0;
    for (USHORT i = 0; i < n; i++)
        if (!mo_sys((UINT_PTR)fr[i])) { owner = (UINT_PTR)fr[i]; break; }
    if (!owner && !mo_sys(ra)) owner = ra;
    if (!kind) kind = mo_in(ra, 0) ? MOK_HEAP : (mo_in(ra, 1) || mo_in(ra, 2)) ? MOK_VALLOC : MOK_OTHER;
    UINT s = (UINT)(base >> 16) & (MO_SLOTS - 1);
    g_moCaller[s] = (DWORD)owner;
    g_moKind[s] = kind;
}
static void mo_forget(UINT_PTR base) {
    UINT s = (UINT)(base >> 16) & (MO_SLOTS - 1);
    g_moCaller[s] = 0; g_moKind[s] = MOK_NONE;
}
static LONG NTAPI h_NtAlloc(HANDLE p, PVOID *base, ULONG_PTR zb, PSIZE_T size, ULONG type, ULONG prot) {
    LONG st = o_NtAlloc(p, base, zb, size, type, prot);
    if (st >= 0 && (type & MEM_RESERVE) && p == GetCurrentProcess() && base && *base)
        mo_note((UINT_PTR)*base, (UINT_PTR)__builtin_return_address(0), 0);
    return st;
}
static LONG NTAPI h_NtFree(HANDLE p, PVOID *base, PSIZE_T size, ULONG type) {
    LONG st = o_NtFree(p, base, size, type);
    if (st >= 0 && (type & MEM_RELEASE) && p == GetCurrentProcess() && base && *base) mo_forget((UINT_PTR)*base);
    return st;
}
static LONG NTAPI h_NtAllocEx(HANDLE p, PVOID *base, PSIZE_T size, ULONG type, ULONG prot, void *ext, ULONG n) {
    LONG st = o_NtAllocEx(p, base, size, type, prot, ext, n);
    if (st >= 0 && (type & MEM_RESERVE) && p == GetCurrentProcess() && base && *base)
        mo_note((UINT_PTR)*base, (UINT_PTR)__builtin_return_address(0), MOK_EX);
    return st;
}
static LONG NTAPI h_NtMap(HANDLE sec, HANDLE p, PVOID *base, ULONG_PTR zb, SIZE_T commit, PLARGE_INTEGER off, PSIZE_T view,
                          DWORD inherit, ULONG type, ULONG prot) {
    LONG st = o_NtMap(sec, p, base, zb, commit, off, view, inherit, type, prot);
    if (st >= 0 && p == GetCurrentProcess() && base && *base) mo_note((UINT_PTR)*base, (UINT_PTR)__builtin_return_address(0), MOK_MAP);
    return st;
}
static LONG NTAPI h_NtMapEx(HANDLE sec, HANDLE p, PVOID *base, PLARGE_INTEGER off, PSIZE_T view, ULONG type, ULONG prot,
                            void *ext, ULONG n) {
    LONG st = o_NtMapEx(sec, p, base, off, view, type, prot, ext, n);
    if (st >= 0 && p == GetCurrentProcess() && base && *base) mo_note((UINT_PTR)*base, (UINT_PTR)__builtin_return_address(0), MOK_MAP);
    return st;
}
static LONG NTAPI h_NtUnmap(HANDLE p, PVOID base) {
    LONG st = o_NtUnmap(p, base);
    if (st >= 0 && p == GetCurrentProcess() && base) mo_forget((UINT_PTR)base);
    return st;
}
static LONG NTAPI h_NtUnmapEx(HANDLE p, PVOID base, ULONG flags) {
    LONG st = o_NtUnmapEx(p, base, flags);
    if (st >= 0 && p == GetCurrentProcess() && base) mo_forget((UINT_PTR)base);
    return st;
}
/* Regions that exist before the hooks: owner unknown. */
static void mo_mark_existing(void) {
    SYSTEM_INFO si; GetSystemInfo(&si);
    UINT_PTR a = (UINT_PTR)si.lpMinimumApplicationAddress, end = (UINT_PTR)si.lpMaximumApplicationAddress;
    MEMORY_BASIC_INFORMATION mi;
    while (a < end && VirtualQuery((void *)a, &mi, sizeof mi)) {
        if (mi.State != MEM_FREE && mi.AllocationBase) g_moKind[((UINT_PTR)mi.AllocationBase >> 16) & (MO_SLOTS - 1)] = MOK_BEFORE;
        if ((UINT_PTR)mi.BaseAddress + mi.RegionSize <= a) break;
        a = (UINT_PTR)mi.BaseAddress + mi.RegionSize;
    }
}
void mem_install_early(void) {
    if (!cfg.mem_owners) return;
    g_moCaller = (DWORD *)VirtualAlloc(NULL, MO_SLOTS * (sizeof(DWORD) + 1), MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!g_moCaller) { slog("Owners: no memory for the table, off"); return; }
    g_moKind = (BYTE *)(g_moCaller + MO_SLOTS);
    HMODULE nt = GetModuleHandleA("ntdll.dll");
    mo_range(nt, 0);
    mo_range(GetModuleHandleA("kernelbase.dll"), 1);
    mo_range(GetModuleHandleA("kernel32.dll"), 2);
    GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)mo_note, &g_moSelf);
    mo_range(g_moSelf, 3);
    mo_mark_existing();
    void *pa = nt ? (void *)GetProcAddress(nt, "NtAllocateVirtualMemory") : NULL;
    void *pf = nt ? (void *)GetProcAddress(nt, "NtFreeVirtualMemory") : NULL;
    MH_STATUS a = pa ? MH_CreateHook(pa, (void *)h_NtAlloc, (void **)&o_NtAlloc) : MH_ERROR_FUNCTION_NOT_FOUND;
    MH_STATUS f = pf ? MH_CreateHook(pf, (void *)h_NtFree, (void **)&o_NtFree) : MH_ERROR_FUNCTION_NOT_FOUND;
    slog("Owners: NtAllocateVirtualMemory hook %s, NtFreeVirtualMemory hook %s", MH_StatusToString(a), MH_StatusToString(f));
    if (a != MH_OK || f != MH_OK) {   /* without the free hook, reused addresses would keep stale owners */
        if (a == MH_OK) MH_RemoveHook(pa);
        if (f == MH_OK) MH_RemoveHook(pf);
        cfg.mem_owners = 0;
        return;
    }
    /* The other ways memory gets into the process (optional: the Ex calls are newer than Windows 10 1803). A mapping
       hook without its unmap hook would leave stale owners, so they go in pairs. */
    void *pae = (void *)GetProcAddress(nt, "NtAllocateVirtualMemoryEx");
    MH_STATUS ae = pae ? MH_CreateHook(pae, (void *)h_NtAllocEx, (void **)&o_NtAllocEx) : MH_ERROR_FUNCTION_NOT_FOUND;
    const char *pairs[2][2] = {{"NtMapViewOfSection", "NtUnmapViewOfSection"}, {"NtMapViewOfSectionEx", "NtUnmapViewOfSectionEx"}};
    void *det[2][2] = {{(void *)h_NtMap, (void *)h_NtUnmap}, {(void *)h_NtMapEx, (void *)h_NtUnmapEx}};
    void **orig[2][2] = {{(void **)&o_NtMap, (void **)&o_NtUnmap}, {(void **)&o_NtMapEx, (void **)&o_NtUnmapEx}};
    MH_STATUS ms[2] = {MH_ERROR_FUNCTION_NOT_FOUND, MH_ERROR_FUNCTION_NOT_FOUND};
    for (int i = 0; i < 2; i++) {
        void *pm = (void *)GetProcAddress(nt, pairs[i][0]), *pu = (void *)GetProcAddress(nt, pairs[i][1]);
        if (!pm || !pu) continue;
        MH_STATUS m = MH_CreateHook(pm, det[i][0], orig[i][0]), u = MH_CreateHook(pu, det[i][1], orig[i][1]);
        if (m != MH_OK || u != MH_OK) {
            if (m == MH_OK) MH_RemoveHook(pm);
            if (u == MH_OK) MH_RemoveHook(pu);
            ms[i] = m != MH_OK ? m : u;
        } else ms[i] = MH_OK;
    }
    slog("Owners: NtAllocateVirtualMemoryEx hook %s, NtMapViewOfSection/Unmap hooks %s, NtMapViewOfSectionEx/UnmapEx hooks %s",
         MH_StatusToString(ae), MH_StatusToString(ms[0]), MH_StatusToString(ms[1]));
    g_memTrack = 1;
    g_mtBase = mem_private_now();
}

/* Private memory growth by D3D call during loads (ex.c wraps its creation and lock hooks in mem_track_begin/end):
   K32GetProcessMemoryInfo's PrivateUsage counts the memory the kernel and driver commit for the process too. */
typedef struct { DWORD cb, PageFaultCount; SIZE_T PeakWorkingSetSize, WorkingSetSize, QuotaPeakPagedPoolUsage,
    QuotaPagedPoolUsage, QuotaPeakNonPagedPoolUsage, QuotaNonPagedPoolUsage, PagefileUsage, PeakPagefileUsage, PrivateUsage; } MemPmc;
static const char *const k_mtName[MT_N] = {"vertex buffer creation", "vertex buffer locks", "vertex buffer unlocks",
                                           "index buffer creation", "index buffer locks", "index buffer unlocks",
                                           "texture creation", "texture locks", "texture unlocks (uploads)"};
int g_memTrack;                              /* Owners on: ex.c measures its calls */
int g_memInLoad;                             /* loading.c: a loading screen is up */
static volatile LONGLONG g_mtSum[MT_N];
static volatile LONG g_mtCalls[MT_N];
static LONGLONG mem_private_now(void) {
    static BOOL (WINAPI *gpmi)(HANDLE, void *, DWORD);
    if (!gpmi) gpmi = (BOOL (WINAPI *)(HANDLE, void *, DWORD))GetProcAddress(GetModuleHandleA("kernel32.dll"), "K32GetProcessMemoryInfo");
    MemPmc pm = {sizeof pm};
    return gpmi && gpmi(GetCurrentProcess(), &pm, sizeof pm) ? (LONGLONG)pm.PrivateUsage : 0;
}
static __thread int t_mtDepth;               /* a measured call inside a measured call counts for the outer one only */
LONGLONG mem_track_begin(void) {
    if (!g_memTrack || !g_memInLoad || t_mtDepth) return -1;
    t_mtDepth = 1;
    return mem_private_now();
}
void mem_track_end(int cat, LONGLONG start) {
    if (start < 0) return;
    t_mtDepth = 0;
    if (cat < 0 || cat >= MT_N) return;
    LONGLONG d = mem_private_now() - start;
    InterlockedExchangeAdd64(&g_mtSum[cat], d);
    InterlockedIncrement(&g_mtCalls[cat]);
}
static void mt_report(const char *when) {
    LONGLONG now = mem_private_now(), grew = now - g_mtBase, inCalls = 0;
    LONG calls = 0;
    for (int i = 0; i < MT_N; i++) { inCalls += g_mtSum[i]; calls += g_mtCalls[i]; }
    if (calls) {
        slog("Owners %s: private memory %+lld MB since the last report; during D3D calls in loads (%ld calls) %+lld MB:", when,
             grew / 1048576, calls, inCalls / 1048576);
        for (int i = 0; i < MT_N; i++)
            if (g_mtCalls[i]) slog("  %+7lld MB  %s (%ld calls)", g_mtSum[i] / 1048576, k_mtName[i], g_mtCalls[i]);
        slog("  %+7lld MB  elsewhere", (grew - inCalls) / 1048576);
    }
    for (int i = 0; i < MT_N; i++) { g_mtSum[i] = 0; g_mtCalls[i] = 0; }
    g_mtBase = now;
}

typedef struct { HMODULE m; BYTE kind; UINT_PTR addr; unsigned long long bytes; unsigned allocs; } MoGroup;
#define MO_GROUPS 48
static void mo_name(const MoGroup *g, char *out, int n) {
    char path[MAX_PATH], sys[MAX_PATH];
    if (!g->m || !GetModuleFileNameA(g->m, path, MAX_PATH)) {
        if (g->kind == MOK_NONE || g->kind == MOK_NONEMAP || g->kind == MOK_BEFORE) snprintf(out, n, "-");
        else snprintf(out, n, "code at %08lx (no module)", (unsigned long)g->addr);
        return;
    }
    const char *b = strrchr(path, '\\');
    UINT sl = GetSystemDirectoryA(sys, MAX_PATH);
    int system = sl && !_strnicmp(path, sys, sl);
    snprintf(out, n, "%s%s", b ? b + 1 : path, g->m == g_moSelf ? " (SH3Fix)" : system ? " (Windows)" : "");
}
static void mo_report(const char *when) {
    if (!cfg.mem_owners || !g_moCaller) return;
    MoGroup g[MO_GROUPS];
    int ng = 0;
    unsigned long long total = 0, mapped = 0;
    SYSTEM_INFO si; GetSystemInfo(&si);
    UINT_PTR a = (UINT_PTR)si.lpMinimumApplicationAddress, end = (UINT_PTR)si.lpMaximumApplicationAddress;
    MEMORY_BASIC_INFORMATION mi;
    while (a < end && VirtualQuery((void *)a, &mi, sizeof mi)) {
        if (mi.State == MEM_COMMIT && (mi.Type == MEM_PRIVATE || mi.Type == MEM_MAPPED)) {
            UINT s = (UINT)((UINT_PTR)mi.AllocationBase >> 16) & (MO_SLOTS - 1);
            BYTE k = g_moKind[s];
            if (mi.Type == MEM_MAPPED) {   /* views: owned by a map call, else made without one */
                mapped += mi.RegionSize;
                if (k != MOK_MAP && k != MOK_BEFORE) k = MOK_NONEMAP;
            } else if (k == MOK_MAP) k = MOK_NONE;   /* stale: the view went without an unmap we saw */
            UINT_PTR c = k == MOK_NONE || k == MOK_NONEMAP ? 0 : g_moCaller[s];
            HMODULE m = NULL;
            if (c) GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)c, &m);
            int i = 0;
            while (i < ng && !(g[i].m == m && g[i].kind == k && (m || g[i].addr == c))) i++;
            if (i == ng) {
                if (ng < MO_GROUPS) { memset(&g[ng], 0, sizeof g[ng]); g[ng].m = m; g[ng].kind = k; g[ng].addr = c; ng++; }
                else i = MO_GROUPS - 1;   /* full: the last group takes the rest */
            }
            g[i].bytes += mi.RegionSize;
            if (mi.BaseAddress == mi.AllocationBase) g[i].allocs++;
            total += mi.RegionSize;
        }
        if ((UINT_PTR)mi.BaseAddress + mi.RegionSize <= a) break;
        a = (UINT_PTR)mi.BaseAddress + mi.RegionSize;
    }
    for (int i = 1; i < ng; i++)   /* largest first */
        for (int j = i; j > 0 && g[j].bytes > g[j - 1].bytes; j--) { MoGroup t = g[j]; g[j] = g[j - 1]; g[j - 1] = t; }
    slog("Owners %s: %llu MB of committed private and mapped memory (%llu MB mapped), by who reserved it:", when,
         total >> 20, mapped >> 20);
    unsigned long long shown = 0;
    for (int i = 0; i < ng && i < 16; i++) {
        if (g[i].bytes < (1u << 20) && i >= 4) break;
        char name[MAX_PATH + 16];
        mo_name(&g[i], name, sizeof name);
        slog("  %6llu MB  %s %s (%u regions)", g[i].bytes >> 20, k_mokName[g[i].kind], name, g[i].allocs);
        shown += g[i].bytes;
    }
    if (total > shown) slog("  %6llu MB  the rest", (total - shown) >> 20);
    mt_report(when);
}

/* ---------- MeshData: CPU-side arrays of the meshes given draw lists ---------- */
/* sGeometry (notes/types/engine_types.h): counts at +0x28 vertices, +0x2c faces, +0x30 texture coordinates; arrays at
   +0x38 vertices (12 bytes each), +0x3c normals (12), +0x44 faces (16), +0x60 texture coordinates (8), +0x64 colours
   (4 per vertex); +0x98 the mesh it was copied from, +0xa6 bit 0: vertices/normals/faces its own, bit 1: texture
   coordinates its own. A copy without those bits points at its source's arrays. */
enum { MD_VERT, MD_NORM, MD_FACE, MD_UV, MD_COL, MD_N };
static const int k_mdOff[MD_N] = {0x38, 0x3c, 0x44, 0x60, 0x64};
#define MD_CAP 65536
static UINT_PTR *g_mdSeen;                   /* meshes counted since the last report */
static unsigned g_mdSeenN;
static struct { unsigned meshes, copies, again; unsigned long long b[MD_N], kept; } g_md;
static void (__thiscall *o_CreateDrawList)(void *, BYTE, BYTE, BYTE, BYTE);

static int md_seen(UINT_PTR g) {   /* 1 = counted already; else remembers it */
    if (!g_mdSeen) g_mdSeen = (UINT_PTR *)VirtualAlloc(NULL, MD_CAP * sizeof(UINT_PTR), MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!g_mdSeen) return 0;
    UINT i = (UINT)((g >> 3) * 2654435761u) & (MD_CAP - 1);
    for (; g_mdSeen[i]; i = (i + 1) & (MD_CAP - 1))
        if (g_mdSeen[i] == g) return 1;
    if (g_mdSeenN >= MD_CAP * 3 / 4) return 0;
    g_mdSeen[i] = g; g_mdSeenN++;
    return 0;
}
/* Sizes of the arrays this mesh owns (0 for absent or borrowed ones). 0 when the counts look wrong. */
static int md_sizes(const BYTE *g, unsigned long long sz[MD_N]) {
    LONG nv = FIELD(g, 0x28, LONG), nf = FIELD(g, 0x2c, LONG), nt = FIELD(g, 0x30, LONG);
    if (nv < 0 || nf < 0 || nt < 0 || nv > (1 << 24) || nf > (1 << 24) || nt > (1 << 24)) return 0;
    const void *src = FIELD(g, 0x98, void *);
    BYTE own = FIELD(g, 0xa6, BYTE);
    const unsigned long long per[MD_N] = {12ull * nv, 12ull * nv, 16ull * nf, 8ull * nt, 4ull * nv};
    const int owned[MD_N] = {!src || (own & 1), !src || (own & 1), !src || (own & 1), !src || (own & 2), !src};
    for (int i = 0; i < MD_N; i++) sz[i] = FIELD(g, k_mdOff[i], void *) && owned[i] ? per[i] : 0;
    return 1;
}
static void __fastcall h_CreateDrawList(BYTE *g, void *edx, BYTE a, BYTE b, BYTE c, BYTE d) {
    (void)edx;
    unsigned long long sz[MD_N];
    void *before[MD_N];
    int counted = 0;
    if (g && readable(g, 0xac)) {
        if (md_seen((UINT_PTR)g)) g_md.again++;
        else if (md_sizes(g, sz)) {
            counted = 1;
            g_md.meshes++;
            if (FIELD(g, 0x98, void *)) g_md.copies++;
            for (int i = 0; i < MD_N; i++) { before[i] = FIELD(g, k_mdOff[i], void *); g_md.b[i] += sz[i]; }
        }
    }
    o_CreateDrawList(g, a, b, c, d);
    if (counted)
        for (int i = 0; i < MD_N; i++)
            if (sz[i] && FIELD(g, k_mdOff[i], void *) == before[i]) g_md.kept += sz[i];
}
static void md_report(const char *when) {
    if (!cfg.mem_mesh_data || !o_CreateDrawList || !(g_md.meshes + g_md.again)) return;
    unsigned long long all = 0;
    for (int i = 0; i < MD_N; i++) all += g_md.b[i];
    slog("MeshData %s: %u meshes given draw lists (%u of them copies of another mesh, %u draw lists made again); their "
         "own CPU-side arrays %llu MB: vertices %llu, normals %llu, faces %llu, texture coordinates %llu, colours %llu MB; "
         "still held after CreateDrawList: %llu MB", when, g_md.meshes, g_md.copies, g_md.again, all >> 20,
         g_md.b[MD_VERT] >> 20, g_md.b[MD_NORM] >> 20, g_md.b[MD_FACE] >> 20, g_md.b[MD_UV] >> 20, g_md.b[MD_COL] >> 20,
         g_md.kept >> 20);
    memset(&g_md, 0, sizeof g_md);
    if (g_mdSeen) { memset(g_mdSeen, 0, MD_CAP * sizeof(UINT_PTR)); g_mdSeenN = 0; }
}

/* ---------- LowFragmentationHeap ---------- */
static void mem_lfh(const char *when) {
    HANDLE hs[256];
    DWORD n = GetProcessHeaps(256, hs);
    if (n > 256) n = 256;
    int already = 0, switched = 0, refused = 0;
    DWORD err = 0;
    for (DWORD i = 0; i < n; i++) {
        ULONG v = 0;
        HeapQueryInformation(hs[i], HeapCompatibilityInformation, &v, sizeof v, NULL);
        if (v == 2) { already++; continue; }
        ULONG two = 2;
        if (HeapSetInformation(hs[i], HeapCompatibilityInformation, &two, sizeof two)) switched++;
        else { refused++; err = GetLastError(); }
    }
    slog("LowFragmentationHeap %s: %lu heaps, %d already low-fragmentation, %d switched, %d refused%s", when, n, already,
         switched, refused, refused ? " (see the last error below)" : "");
    if (refused) slog("LowFragmentationHeap: last refusal error %lu (heaps made with HEAP_NO_SERIALIZE or under a debugger refuse)", err);
}

/* ---------- Kernel's texture loader: CompressPlainTextures and ShareDuplicateTextures ---------- */
/* sTexture (notes/types/engine_types.h): +0x38 MatFlag (4 = mipmaps, 0x40 = colour key), +0x40 DataFormat (3 = screen
   copy, 6 = render target), +0x44 TexFormat (low 6 bits = kind, 0x80 = compression wanted), +0x48 type (0 = 2D),
   +0x4c device block (IDirect3DTexture9 * at +0), +0x50 created. */
#define TEXO_FLAGS   0x38
#define TEXO_DATAFMT 0x40
#define TEXO_FORMAT  0x44
#define TEXO_TYPE    0x48
#define TEXO_DEVBLK  0x4c
#define TEXO_CREATED 0x50
static const BYTE k_texCreate[14] = {0x83, 0xec, 0x54, 0x8b, 0x47, 0x40, 0x89, 0x44, 0x24, 0x0c, 0x80, 0x7f, 0x50, 0x01};
void *sh3fix_tex_orig __asm__("sh3fix_tex_orig");
void sh3fix_tex_before(BYTE *t) __asm__("sh3fix_tex_before");
void sh3fix_tex_after(BYTE *t, int ok) __asm__("sh3fix_tex_after");
/* The loader takes the texture in EDI and returns a bool in AL. */
__attribute__((naked)) static void h_TexCreateStub(void) {
    __asm__ volatile (".intel_syntax noprefix\n"
                      "push edi\n"
                      "push edi\n"
                      "call sh3fix_tex_before\n"
                      "add esp, 4\n"
                      "mov edi, dword ptr [esp]\n"
                      "call dword ptr [sh3fix_tex_orig]\n"
                      "pop edi\n"
                      "push eax\n"
                      "push eax\n"
                      "push edi\n"
                      "call sh3fix_tex_after\n"
                      "add esp, 8\n"
                      "pop eax\n"
                      "ret\n"
                      ".att_syntax\n");
}
static DWORD *g_texRow0;                     /* Kernel's format table, row 0 (uncompressed) */
static int g_texPatched;
static struct { unsigned n; unsigned long long saved; } g_cp;

static IDirect3DTexture9 *tex_device(const BYTE *t) {
    const BYTE *blk = FIELD(t, TEXO_DEVBLK, const BYTE *);
    return blk && readable(blk, 4) ? FIELD(blk, 0, IDirect3DTexture9 *) : NULL;
}

/* ShareDuplicateTextures: live textures by content. Tombstones; rebuilt when they pile up. */
typedef struct { IDirect3DTexture9 *t; DWORD hash[4]; UINT w, h, levels; D3DFORMAT fmt; BYTE tomb; } ShEnt;
#define SH_CAP 16384
static ShEnt *g_sh;
static unsigned g_shUsed, g_shTombs;
static CRITICAL_SECTION g_shCs;
static int g_shareOn;
static struct { unsigned shared, inserted, nohash, full, single; unsigned long long saved; } g_shs;

static int sh_same(const ShEnt *e, const ExDigest *d) {
    return e->w == d->w && e->h == d->h && e->levels == d->levels && e->fmt == d->fmt && !memcmp(e->hash, d->hash, sizeof e->hash);
}
static ShEnt *sh_find(const ExDigest *d) {
    for (UINT i = d->hash[0] & (SH_CAP - 1);; i = (i + 1) & (SH_CAP - 1)) {
        ShEnt *e = &g_sh[i];
        if (!e->t && !e->tomb) return NULL;
        if (e->t && sh_same(e, d)) return e;
    }
}
static void sh_place(ShEnt *tab, const ShEnt *src) {
    UINT i = src->hash[0] & (SH_CAP - 1);
    while (tab[i].t) i = (i + 1) & (SH_CAP - 1);
    tab[i] = *src; tab[i].tomb = 0;
}
static int sh_insert(const ExDigest *d, IDirect3DTexture9 *t) {
    if (g_shUsed + 1 > SH_CAP * 3 / 4) return 0;
    if (g_shUsed + g_shTombs + 1 > SH_CAP * 3 / 4) {   /* rebuild without the tombstones */
        ShEnt *n = (ShEnt *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, SH_CAP * sizeof(ShEnt));
        if (!n) return 0;
        for (UINT i = 0; i < SH_CAP; i++) if (g_sh[i].t) sh_place(n, &g_sh[i]);
        HeapFree(GetProcessHeap(), 0, g_sh);
        g_sh = n; g_shTombs = 0;
    }
    ShEnt e = {t, {d->hash[0], d->hash[1], d->hash[2], d->hash[3]}, d->w, d->h, d->levels, d->fmt, 0};
    UINT i = e.hash[0] & (SH_CAP - 1);
    while (g_sh[i].t) i = (i + 1) & (SH_CAP - 1);   /* first empty or tombstone slot */
    if (g_sh[i].tomb) g_shTombs--;
    g_sh[i] = e;
    g_shUsed++;
    return 1;
}
void mem_texture_gone(IDirect3DTexture9 *t, const DWORD hash[4]) {
    if (!g_sh) return;
    EnterCriticalSection(&g_shCs);
    for (UINT i = hash[0] & (SH_CAP - 1);; i = (i + 1) & (SH_CAP - 1)) {
        ShEnt *e = &g_sh[i];
        if (!e->t && !e->tomb) break;
        if (e->t == t) { e->t = NULL; e->tomb = 1; g_shUsed--; g_shTombs++; break; }
    }
    LeaveCriticalSection(&g_shCs);
}
/* After the loader: give the sTexture an identical live texture instead of its new one, or remember the new one. */
static void sh_texture_made(BYTE *t) {
    if (FIELD(t, TEXO_TYPE, int) != 0 || FIELD(t, TEXO_CREATED, BYTE) != 1) return;
    int df = FIELD(t, TEXO_DATAFMT, int);
    if (df == 3 || df == 6) return;
    BYTE *blk = FIELD(t, TEXO_DEVBLK, BYTE *);
    IDirect3DTexture9 *nt = blk ? FIELD(blk, 0, IDirect3DTexture9 *) : NULL;
    if (!nt) return;
    ExDigest d;
    if (!ex_tex_digest(nt, &d)) { g_shs.nohash++; return; }
    /* Mipmapped textures only: textures the game draws into during play (the menu video, cursor and map surfaces) have
       one level and often start out identical (blank), so sharing them mixed their contents (OAE menu, 2026-12-15). */
    if (d.levels < 2) { g_shs.single++; return; }
    IDirect3DTexture9 *live = NULL;
    int added = 0;
    EnterCriticalSection(&g_shCs);
    ShEnt *e = sh_find(&d);
    if (e && e->t != nt) { live = e->t; live->lpVtbl->AddRef(live); }
    else if (!e) { added = sh_insert(&d, nt); if (!added) g_shs.full++; }
    LeaveCriticalSection(&g_shCs);
    if (live) {
        FIELD(blk, 0, IDirect3DTexture9 *) = live;
        nt->lpVtbl->Release(nt);
        g_shs.shared++; g_shs.saved += d.bytes;
    } else if (added) {
        g_shs.inserted++;
        ex_tex_mark_shared(nt);
    }
}

void sh3fix_tex_before(BYTE *t) {
    g_texPatched = 0;
    if (!cfg.mem_compress_plain || !g_texRow0 || !t || FIELD(t, TEXO_CREATED, BYTE) == 1) return;
    DWORD fmt = FIELD(t, TEXO_FORMAT, DWORD), fl = FIELD(t, TEXO_FLAGS, DWORD), low = fmt & 0x3f;
    int df = FIELD(t, TEXO_DATAFMT, int);
    if ((low != 1 && low != 2) || (fmt & 0x80) || (fl & 0x40) || df == 3 || df == 6 || FIELD(t, TEXO_TYPE, int) != 0) return;
    /* Mipmapped textures only: one-level textures include ones the game writes during play (the OAE menu video, a
       256x256 texture filled every frame, came out black as DXT1 on 2026-12-15). */
    if (!(fl & 4)) return;
    if (g_texRow0[1] != D3DFMT_R5G6B5 || g_texRow0[2] != D3DFMT_R5G6B5) return;
    g_texRow0[1] = g_texRow0[2] = D3DFMT_DXT1;
    g_texPatched = 1;
}
void sh3fix_tex_after(BYTE *t, int ok) {
    if (g_texPatched) {
        g_texRow0[1] = g_texRow0[2] = D3DFMT_R5G6B5;
        g_texPatched = 0;
        IDirect3DTexture9 *dt = tex_device(t);
        D3DSURFACE_DESC dd;
        if (dt && SUCCEEDED(dt->lpVtbl->GetLevelDesc(dt, 0, &dd)) && dd.Format == D3DFMT_DXT1) {
            unsigned long long b = (unsigned long long)dd.Width * dd.Height * 3 / 2;   /* 16 bits -> 4 bits per pixel */
            g_cp.n++;
            g_cp.saved += dt->lpVtbl->GetLevelCount(dt) > 1 ? b + b / 3 : b;
        }
    }
    if (g_shareOn && (ok & 0xff) && t) sh_texture_made(t);
}

/* ---------- content hash of one texture level (ex.c calls it while the staging copy is locked) ---------- */
static DWORD mem_rotl(DWORD x, int r) { return x << r | x >> (32 - r); }
static DWORD mem_fmix(DWORD h) { h ^= h >> 16; h *= 0x85ebca6bu; h ^= h >> 13; h *= 0xc2b2ae35u; return h ^ (h >> 16); }
static UINT mem_bpp(D3DFORMAT f) {
    switch ((DWORD)f) {
    case D3DFMT_A8: case D3DFMT_L8: case D3DFMT_P8: case D3DFMT_A4L4: return 8;
    case D3DFMT_R5G6B5: case D3DFMT_X1R5G5B5: case D3DFMT_A1R5G5B5: case D3DFMT_A4R4G4B4: case D3DFMT_A8L8:
    case D3DFMT_L16: case D3DFMT_V8U8: case D3DFMT_X4R4G4B4: return 16;
    case D3DFMT_R8G8B8: return 24;
    case D3DFMT_A16B16G16R16: case D3DFMT_A16B16G16R16F: case D3DFMT_G32R32F: return 64;
    case D3DFMT_A32B32G32R32F: return 128;
    default: return 32;
    }
}
/* Adds the level's 128-bit hash to hash[] (a sum, so the order of the levels doesn't matter; the level number is in
   the seed). Rows are read up to their used bytes, not the pitch. */
void mem_hash_level(const BYTE *bits, INT pitch, UINT w, UINT h, D3DFORMAT fmt, UINT level, DWORD hash[4]) {
    UINT rows, rowBytes;
    if (fmt == D3DFMT_DXT1) { rows = (h + 3) / 4; rowBytes = (w + 3) / 4 * 8; }
    else if (fmt == D3DFMT_DXT2 || fmt == D3DFMT_DXT3 || fmt == D3DFMT_DXT4 || fmt == D3DFMT_DXT5) { rows = (h + 3) / 4; rowBytes = (w + 3) / 4 * 16; }
    else { rows = h; rowBytes = (w * mem_bpp(fmt) + 7) / 8; }
    DWORD a = 0x9e3779b9u + level, b = 0x85ebca6bu ^ (level * 0x27d4eb2fu), c = 0xc2b2ae35u + rowBytes, d = 0x165667b1u ^ rows;
    for (UINT y = 0; y < rows; y++) {
        const BYTE *p = bits + (INT_PTR)y * pitch;
        UINT n = rowBytes;
        for (; n >= 16; n -= 16, p += 16) {
            DWORD w0, w1, w2, w3;
            memcpy(&w0, p, 4); memcpy(&w1, p + 4, 4); memcpy(&w2, p + 8, 4); memcpy(&w3, p + 12, 4);
            a = mem_rotl(a ^ w0 * 0xcc9e2d51u, 15) * 0x1b873593u + 0xe6546b64u;
            b = mem_rotl(b ^ w1 * 0x1b873593u, 13) * 0xcc9e2d51u + 0x561ccd1bu;
            c = mem_rotl(c ^ w2 * 0x38b34ae5u, 17) * 0xa1e38b93u + 0x0bcaa747u;
            d = mem_rotl(d ^ w3 * 0xa1e38b93u, 11) * 0x38b34ae5u + 0x96cd1c35u;
        }
        for (; n >= 4; n -= 4, p += 4) {
            DWORD w0, t;
            memcpy(&w0, p, 4);
            a = mem_rotl(a ^ w0 * 0xcc9e2d51u, 15) * 0x1b873593u + 0xe6546b64u;
            t = a; a = b; b = c; c = d; d = t;
        }
        for (; n; n--, p++) d = (d ^ *p) * 0x01000193u;
    }
    a += b + c + d; b += a; c += a; d += a;
    hash[0] += mem_fmix(a); hash[1] += mem_fmix(b ^ 0x5bd1e995u); hash[2] += mem_fmix(c + 0x27d4eb2fu); hash[3] += mem_fmix(d ^ level);
}

/* ---------- setup and report ---------- */
void mem_install(void) {
    if (cfg.mem_lfh) mem_lfh("at start");
    HMODULE k = (HMODULE)g_kernel;
    if (!k) {
        if (cfg.mem_mesh_data || cfg.mem_compress_plain || cfg.mem_share_textures) slog("[Memory]: Kernel.dll not loaded, Kernel options off");
        return;
    }
    if (cfg.mem_mesh_data)
        slog("MeshData: sGeometry::CreateDrawList hook %s",
             MH_StatusToString(hook_export(k, "?CreateDrawList@sGeometry@@UAEX_N000@Z", (void *)h_CreateDrawList, &o_CreateDrawList)));
    if (cfg.mem_share_textures && cfg.d3d9ex != 1) {
        slog("ShareDuplicateTextures: needs [System] D3D9Ex=1 (the textures' contents are seen through its staging copies), off");
        cfg.mem_share_textures = 0;
    }
    if (cfg.mem_compress_plain) {
        DWORD *row0 = (DWORD *)(g_kernel + KERNEL_TEX_FORMATS);
        if (readable(row0, 3 * sizeof(DWORD)) && row0[1] == D3DFMT_R5G6B5 && row0[2] == D3DFMT_R5G6B5) g_texRow0 = row0;
        else { slog("CompressPlainTextures: Kernel's format table not recognised, off"); cfg.mem_compress_plain = 0; }
    }
    if (!cfg.mem_compress_plain && !cfg.mem_share_textures) return;
    if (!hook_checked("[Memory]: texture loader Kernel+0x19910", (BYTE *)g_kernel + KERNEL_TEX_CREATE, k_texCreate, sizeof k_texCreate,
                      0, NULL, 0, (void *)h_TexCreateStub, &sh3fix_tex_orig)) {
        cfg.mem_compress_plain = cfg.mem_share_textures = 0;
        g_texRow0 = NULL;
        return;
    }
    if (cfg.mem_share_textures) {
        InitializeCriticalSection(&g_shCs);
        g_sh = (ShEnt *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, SH_CAP * sizeof(ShEnt));
        g_shareOn = g_sh != NULL;
        g_exHash = g_shareOn;
        slog("ShareDuplicateTextures: %s", g_shareOn ? "on" : "no memory for the table, off");
    }
    if (cfg.mem_compress_plain)
        slog("CompressPlainTextures: mipmapped 16-bit R5G6B5 textures become DXT1");
}

void mem_report(const char *when) {
    mo_report(when);
    md_report(when);
    if (cfg.mem_lfh && !strcmp(when, "after load")) mem_lfh(when);
    if (cfg.mem_compress_plain && g_cp.n)
        slog("CompressPlainTextures %s: %u textures made DXT1 instead of R5G6B5 so far (~%llu MB less video memory)", when, g_cp.n, g_cp.saved >> 20);
    if (g_shareOn) {
        unsigned rewritten = 0, live;
        EnterCriticalSection(&g_shCs);
        live = g_shUsed;
        for (UINT i = 0; i < SH_CAP; i++) if (g_sh[i].t && ex_tex_rewritten(g_sh[i].t)) rewritten++;
        LeaveCriticalSection(&g_shCs);
        slog("ShareDuplicateTextures %s: %u textures given an identical live texture so far (~%llu MB of video memory saved); "
             "%u distinct live textures in the table, %u table full; %u without mip levels left alone; %u textures without a "
             "content hash (written in parts or again); %u textures in the table written again after their upload", when,
             g_shs.shared, g_shs.saved >> 20, live, g_shs.full, g_shs.single, g_shs.nohash, rewritten);
    }
}
