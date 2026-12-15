/* Tests for loadfast.c (FastMeshOptimizer, FastTextureUpload): each fast function against a literal reference port of
   the Kernel.dll function it replaces (from the disassembly of Kernel 1.4b: 0x10015ac0/0x100159a0, 0x1001bd90,
   0x1001b6f0), on random and structured inputs. Included by unit.c. */

static unsigned g_lfRng = 12345;
static unsigned lf_rand(void) { g_lfRng = g_lfRng * 1103515245u + 12345u; return g_lfRng >> 8; }

/* ---------- reference: the vertex-cache optimiser as the original runs it ---------- */
static struct {
    BYTE *emitted; WORD *cursor; WORD *out; BYTE *adj; int steps; int cache[16]; int cachePos; int endPos;
} R;
static void ref_emit(const WORD *idx, int face, int *remaining, int base) {
    const WORD *tri = idx + face * 3;
    for (int k = 0; k < 3; k++) {
        int v = tri[k] - base;
        BYTE *e = R.adj + v * 0x22;
        if (e[1] == 0) {
            int old = R.cache[R.cachePos];
            if (old != -1) R.adj[old * 0x22 + 1] = 0;
            R.cache[R.cachePos] = v;
            R.cachePos++;
            e[1] = 1;
            if (R.cachePos >= 16) R.cachePos = 0;
        }
        for (int j = 0; j < e[0]; j++) {
            WORD *f = (WORD *)(e + 2) + j;
            if (*f == (unsigned)face) {
                e[0]--;
                *f = ((WORD *)(e + 2))[e[0]];
                j--;
            }
        }
    }
    R.emitted[face] = 1;
    memcpy(R.cursor, tri, 6);
    R.cursor += 3;
    (*remaining)--;
    R.steps = 0;
}
static void ref_vc_opt(int numV, WORD *idx, int count, int base) {
    int faces = count / 3, remaining = faces;
    R.out = (WORD *)malloc((size_t)count * 2 + 2); R.cursor = R.out;
    R.adj = (BYTE *)malloc((size_t)numV * 0x22 + 1);
    for (int i = 0; i < numV; i++) { R.adj[i * 0x22] = 0; R.adj[i * 0x22 + 1] = 0; memset(R.adj + i * 0x22 + 2, 0xcd, 32); }
    R.emitted = (BYTE *)malloc((size_t)faces + 1);
    R.steps = 16; R.cachePos = 0; R.endPos = -1;
    for (int i = 0; i < count; i++) {
        BYTE *e = R.adj + (idx[i] - base) * 0x22;
        if (e[0] < 16) { ((WORD *)(e + 2))[e[0]] = (WORD)((unsigned)i / 3); e[0]++; }
    }
    for (int i = 0; i < 16; i++) R.cache[i] = -1;
    memset(R.emitted, 0, (size_t)remaining);
    if (remaining) {
        int pos = -1;
        do {
            if (R.steps == 16) {
                pos = R.cachePos;
                int f = 0;
                while (f < faces && R.emitted[f]) f++;
                ref_emit(idx, f, &remaining, base);
            }
            int v = R.cache[pos];
            if (v != -1) {
                BYTE *e = R.adj + v * 0x22;
                while (e[0]) {
                    ref_emit(idx, ((WORD *)(e + 2))[0], &remaining, base);
                    e = R.adj + R.cache[pos] * 0x22;
                }
            }
            R.steps++;
            if (++pos >= 16) pos = 0;
        } while (remaining);
        R.endPos = pos;
    }
    memcpy(idx, R.out, (size_t)count * 2);
    free(R.out); free(R.adj); free(R.emitted);
}

/* A mesh: kind 0 random triangles, 1 a grid (shuffled triangle order), 2 fans around hubs (vertices with > 16 faces). */
static int lf_mesh(int kind, int base, WORD *idx, int maxIdx, int *numV) {
    int n = 0;
    if (kind == 0) {
        int nv = 3 + (int)(lf_rand() % 1500), faces = 1 + (int)(lf_rand() % 2500);
        if (faces * 3 > maxIdx) faces = maxIdx / 3;
        for (int i = 0; i < faces * 3; i++) idx[n++] = (WORD)(base + (int)(lf_rand() % (unsigned)nv));
        *numV = nv;
    } else if (kind == 1) {
        int gw = 2 + (int)(lf_rand() % 60), gh = 2 + (int)(lf_rand() % 60);
        for (int y = 0; y + 1 < gh; y++)
            for (int x = 0; x + 1 < gw && n + 6 <= maxIdx; x++) {
                int a = y * gw + x, b = a + 1, c = a + gw, d = c + 1;
                idx[n++] = (WORD)(base + a); idx[n++] = (WORD)(base + c); idx[n++] = (WORD)(base + b);
                idx[n++] = (WORD)(base + b); idx[n++] = (WORD)(base + c); idx[n++] = (WORD)(base + d);
            }
        for (int f = n / 3 - 1; f > 0; f--) {   /* shuffle the triangles */
            int g = (int)(lf_rand() % (unsigned)(f + 1));
            WORD t[3]; memcpy(t, idx + f * 3, 6); memcpy(idx + f * 3, idx + g * 3, 6); memcpy(idx + g * 3, t, 6);
        }
        *numV = gw * gh;
    } else {
        int hubs = 1 + (int)(lf_rand() % 4), ring = 20 + (int)(lf_rand() % 40), nv = hubs * (ring + 1);
        for (int h = 0; h < hubs; h++)
            for (int i = 0; i < ring && n + 3 <= maxIdx; i++) {
                int hub = h * (ring + 1);
                idx[n++] = (WORD)(base + hub); idx[n++] = (WORD)(base + hub + 1 + i); idx[n++] = (WORD)(base + hub + 1 + (i + 1) % ring);
            }
        *numV = nv;
    }
    return n;
}

TEST(t_loadfast_vc_opt) {
    enum { MAXI = 90000 };   /* the speed grid below has 119 * 119 * 6 = 84966 indices */
    WORD *a = (WORD *)malloc(MAXI * 2), *b = (WORD *)malloc(MAXI * 2), *src = (WORD *)malloc(MAXI * 2);
    int bad = 0;
    for (int t = 0; t < 600; t++) {
        int base = (int)(lf_rand() % 3) * 37, numV;
        int n = lf_mesh(t % 3, base, src, 30000, &numV);
        memcpy(a, src, (size_t)n * 2); memcpy(b, src, (size_t)n * 2);
        ref_vc_opt(numV, a, n, base);
        VcState s;
        CHECK(vc_reorder(&s, numV, b, n, base, 0));
        int same = !memcmp(a, b, (size_t)n * 2) && s.cachePos == R.cachePos && s.steps == R.steps && s.endPos == R.endPos &&
                   !memcmp(s.cache, R.cache, sizeof s.cache);
        if (!same && bad++ < 5) printf("  vc mesh %d (kind %d, %d vertices, %d indices) differs\n", t, t % 3, numV, n);
    }
    CHECK_I(bad, 0);
    /* (counts that aren't a multiple of 3 are not tested: the original lists the leftover indices as a face that doesn't
       exist and writes past its output; CreateDrawList always passes whole triangles) */
    WORD odd2[3];
    VcState s;
    /* empty input */
    CHECK(vc_reorder(&s, 0, odd2, 0, 0, 0));
    CHECK_I(s.endPos, -1);
    CHECK_I(s.steps, 16);

    /* speed on one large shuffled grid (printed, not checked) */
    int numV;
    g_lfRng = 777;
    int n = 0;
    {   /* 120x120 grid */
        int gw = 120, gh = 120;
        for (int y = 0; y + 1 < gh; y++)
            for (int x = 0; x + 1 < gw; x++) {
                int p = y * gw + x;
                src[n++] = (WORD)p; src[n++] = (WORD)(p + gw); src[n++] = (WORD)(p + 1);
                src[n++] = (WORD)(p + 1); src[n++] = (WORD)(p + gw); src[n++] = (WORD)(p + gw + 1);
            }
        for (int f = n / 3 - 1; f > 0; f--) {
            int g = (int)(lf_rand() % (unsigned)(f + 1));
            WORD t[3]; memcpy(t, src + f * 3, 6); memcpy(src + f * 3, src + g * 3, 6); memcpy(src + g * 3, t, 6);
        }
        numV = gw * gh;
    }
    LARGE_INTEGER q0, q1, q2;
    memcpy(a, src, (size_t)n * 2); memcpy(b, src, (size_t)n * 2);
    QueryPerformanceCounter(&q0);
    ref_vc_opt(numV, a, n, 0);
    QueryPerformanceCounter(&q1);
    vc_reorder(&s, numV, b, n, 0, 0);
    QueryPerformanceCounter(&q2);
    CHECK(!memcmp(a, b, (size_t)n * 2));
    if (g_verbose)
        printf("  vertex-cache optimiser, grid of %d faces: original %.1f ms, fast %.1f ms\n", n / 3,
               (q1.QuadPart - q0.QuadPart) * 1000.0 / g_qpf.QuadPart, (q2.QuadPart - q1.QuadPart) * 1000.0 / g_qpf.QuadPart);
    /* 7000 separate quads in shuffled order (foliage cards, debris: every piece ends in a restart) */
    n = 0;
    for (int q = 0; q < 7000; q++) {
        int p = q * 4;
        src[n++] = (WORD)p; src[n++] = (WORD)(p + 1); src[n++] = (WORD)(p + 2);
        src[n++] = (WORD)(p + 2); src[n++] = (WORD)(p + 1); src[n++] = (WORD)(p + 3);
    }
    for (int f = n / 3 - 1; f > 0; f--) {
        int g = (int)(lf_rand() % (unsigned)(f + 1));
        WORD t[3]; memcpy(t, src + f * 3, 6); memcpy(src + f * 3, src + g * 3, 6); memcpy(src + g * 3, t, 6);
    }
    numV = 28000;
    memcpy(a, src, (size_t)n * 2); memcpy(b, src, (size_t)n * 2);
    QueryPerformanceCounter(&q0);
    ref_vc_opt(numV, a, n, 0);
    QueryPerformanceCounter(&q1);
    vc_reorder(&s, numV, b, n, 0, 0);
    QueryPerformanceCounter(&q2);
    CHECK(!memcmp(a, b, (size_t)n * 2));
    if (g_verbose)
        printf("  vertex-cache optimiser, %d separate quads: original %.1f ms, fast %.1f ms\n", n / 6,
               (q1.QuadPart - q0.QuadPart) * 1000.0 / g_qpf.QuadPart, (q2.QuadPart - q1.QuadPart) * 1000.0 / g_qpf.QuadPart);
    free(a); free(b); free(src);
}

/* The hook stub: vertex count in EAX, cdecl(idx, count, base); the Kernel globals written as the original leaves them. */
static BYTE g_lfKernel[0x78000];
/* vc_call_orig puts the vertex count in EAX and calls through sh3fix_vcopt_orig: pointed at the stub, it calls the
   stub as Kernel's CreateDrawList does. */
static void lf_call_stub(int numV, WORD *idx, int count, int base) {
    void *save = sh3fix_vcopt_orig;
    sh3fix_vcopt_orig = (void *)h_VcOptStub;
    vc_call_orig(numV, idx, count, base);
    sh3fix_vcopt_orig = save;
}
TEST(t_loadfast_vc_stub) {
    UINT_PTR saveK = g_kernel;
    g_kernel = (UINT_PTR)g_lfKernel;
    cfg.ld_fast_mesh = 1;
    WORD src[600], a[600], b[600];
    int numV, n = lf_mesh(1, 5, src, 600, &numV);
    memcpy(a, src, sizeof src); memcpy(b, src, sizeof src);
    ref_vc_opt(numV, a, n, 5);
    lf_call_stub(numV, b, n, 5);
    CHECK(!memcmp(a, b, (size_t)n * 2));
    CHECK_I(*(int *)(g_lfKernel + KERNEL_VC_CACHE_POS), R.cachePos);
    CHECK_I(*(int *)(g_lfKernel + KERNEL_VC_STEPS), R.steps);
    CHECK_I(*(int *)(g_lfKernel + KERNEL_VC_END_POS), R.endPos);
    CHECK(!memcmp(g_lfKernel + KERNEL_VC_CACHE, R.cache, sizeof R.cache));
    CHECK_I(g_vcStats.meshes, 1);
    g_kernel = saveK;
    memset(&g_vcStats, 0, sizeof g_vcStats);
}

/* ---------- FastVertexWeld ----------
   A CreateDrawList frame (the stack slots weld_frame reads and writes) driven the way the game's loop drives it: one
   vertex per corner into +0x58, the result read from +0x10/+0x18, a new vertex appended and put into its bucket's next
   slot (cyclic, 8 per bucket). Vertices come from a pool with many byte permutations of each other: the same byte sum,
   so buckets fill up and slots get replaced. */
#define LF_FRAME 0x44e0
static BYTE g_lfBufObj[0x40];
static void lf_weld_frame_init(BYTE *f, DWORD stride, BYTE *verts) {
    memset(f, 0, LF_FRAME);
    *(DWORD *)(g_lfBufObj + 0x30) = stride;
    *(BYTE **)(f + 0x34) = g_lfBufObj;
    *(BYTE **)(f + 0x28) = verts;
    memset(f + 0x4d8, 0xff, 0x4000);
}
/* the game's code after the block: a new vertex is appended and put into its bucket */
static void lf_weld_after(BYTE *f, BYTE *hashNext, DWORD stride) {
    DWORD idx = *(DWORD *)(f + 0x10), h = *(DWORD *)(f + 0x18), *vcount = (DWORD *)(f + 0x14);
    if (idx != *vcount) return;
    memcpy(*(BYTE **)(f + 0x28) + *vcount * stride, f + 0x58, stride);
    ((WORD *)(f + 0x4d8))[h * 8 + hashNext[h]] = (WORD)idx;
    hashNext[h] = (BYTE)((hashNext[h] + 1) & 7);
    ++*vcount;
}
BYTE *lf_weld_src __asm__("lf_weld_src");
void *lf_weld_entry __asm__("lf_weld_entry");
void *lf_weld_ret __asm__("lf_weld_ret");          /* where the copied original block jumps at its end */
int lf_weld_reps __asm__("lf_weld_reps");
extern char lf_weld_back[] __asm__("lf_weld_back");
extern char lf_weld_back_n[] __asm__("lf_weld_back_n");
/* The game's own block (k_weldBlock) copied into executable memory, followed by jmp [lf_weld_ret]: all its exits
   go to its end (Kernel+0x16425), so it runs as in Kernel. */
static BYTE *lf_orig_block(void) {
    static BYTE *code;
    if (!code) {
        code = (BYTE *)VirtualAlloc(NULL, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
        if (!code) return NULL;
        memcpy(code, k_weldBlock, sizeof k_weldBlock);
        code[sizeof k_weldBlock] = 0xff;
        code[sizeof k_weldBlock + 1] = 0x25;
        void **slot = &lf_weld_ret;
        memcpy(code + sizeof k_weldBlock + 2, &slot, 4);
    }
    return code;
}
/* Runs the entry lf_weld_reps times on one frame copy (speed). */
__attribute__((naked)) static void lf_weld_harness_n(void) {
    __asm__ volatile (".intel_syntax noprefix\n"
                      "push ebx\n push esi\n push edi\n push ebp\n"
                      "sub esp, 0x44e0\n"
                      "cld\n"
                      "mov esi, dword ptr [lf_weld_src]\n"
                      "mov edi, esp\n"
                      "mov ecx, 0x1138\n"
                      "rep movsd\n"
                      "lf_weld_again:\n"
                      "jmp dword ptr [lf_weld_entry]\n"
                      ".globl lf_weld_back_n\n"
                      "lf_weld_back_n:\n"
                      "dec dword ptr [lf_weld_reps]\n"
                      "jnz lf_weld_again\n"
                      "add esp, 0x44e0\n"
                      "pop ebp\n pop edi\n pop esi\n pop ebx\n"
                      "ret\n"
                      ".att_syntax\n");
}
/* Copies the frame at lf_weld_src onto its own stack, jumps to the stub as Kernel's code does, comes back at
   lf_weld_back (sh3fix_weld_back) and copies the frame back. */
__attribute__((naked)) static void lf_weld_harness(void) {
    __asm__ volatile (".intel_syntax noprefix\n"
                      "push ebx\n push esi\n push edi\n push ebp\n"
                      "sub esp, 0x44e0\n"
                      "cld\n"
                      "mov esi, dword ptr [lf_weld_src]\n"
                      "mov edi, esp\n"
                      "mov ecx, 0x1138\n"
                      "rep movsd\n"
                      "jmp dword ptr [lf_weld_entry]\n"
                      ".globl lf_weld_back\n"
                      "lf_weld_back:\n"
                      "cld\n"
                      "mov esi, esp\n"
                      "mov edi, dword ptr [lf_weld_src]\n"
                      "mov ecx, 0x1138\n"
                      "rep movsd\n"
                      "add esp, 0x44e0\n"
                      "pop ebp\n pop edi\n pop esi\n pop ebx\n"
                      "ret\n"
                      ".att_syntax\n");
}
TEST(t_loadfast_weld) {
    static BYTE fA[LF_FRAME], fB[LF_FRAME], vertsA[0x10000 * 56], vertsB[0x10000 * 56];
    static const DWORD strides[] = {12, 16, 20, 24, 28, 32, 36, 40, 48, 56, 13, 0};
    int bad = 0, viaStub = 0;
    unsigned long long matched = 0, corners = 0;
    void *saveBack = sh3fix_weld_back;
    sh3fix_weld_back = lf_weld_back;
    lf_weld_entry = (void *)h_WeldStub;
    for (int si = 0; si < (int)(sizeof strides / sizeof *strides); si++) {
        DWORD stride = strides[si];
        BYTE pool[300][56], hnA[0x400] = {0}, hnB[0x400] = {0};
        for (int p = 0; p < 300; p++) {
            if (p >= 100) {                         /* a permutation of an earlier vertex: same byte sum */
                memcpy(pool[p], pool[p % 100], 56);
                for (DWORD k = 0; k + 1 < stride; k++) {
                    DWORD j = k + lf_rand() % (stride - k);
                    BYTE t = pool[p][k]; pool[p][k] = pool[p][j]; pool[p][j] = t;
                }
            } else for (int k = 0; k < 56; k++) pool[p][k] = (BYTE)(lf_rand() % 7);
        }
        lf_weld_frame_init(fA, stride, vertsA);
        lf_weld_frame_init(fB, stride, vertsB);
        for (int c = 0; c < 6000; c++) {
            const BYTE *v = pool[lf_rand() % 300];
            memcpy(fA + 0x58, v, stride); memcpy(fB + 0x58, v, stride);
            DWORD ri, rh;
            weld_ref(fA, &ri, &rh);
            cfg.ld_fast_weld = 1;
            lf_weld_ret = lf_weld_back;
            if (c & 1) { lf_weld_src = fA; lf_weld_entry = (void *)h_WeldStub; lf_weld_harness(); viaStub++; }
            else weld_frame(fA);
            lf_weld_src = fB; lf_weld_entry = lf_orig_block(); lf_weld_harness();   /* the game's own instructions */
            DWORD gi = *(DWORD *)(fB + 0x10), gh = *(DWORD *)(fB + 0x18);
            if (*(DWORD *)(fA + 0x10) != gi || *(DWORD *)(fA + 0x18) != gh || *(DWORD *)(fA + 0x54) != *(DWORD *)(fB + 0x54)) bad++;
            if (gi != ri || gh != rh) bad++;                  /* the C reference agrees with the machine code too */
            if (gi != *(DWORD *)(fB + 0x14)) matched++;
            corners++;
            lf_weld_after(fA, hnA, stride);
            lf_weld_after(fB, hnB, stride);
        }
        CHECK(!memcmp(fA + 0x4d8, fB + 0x4d8, 0x4000));
        CHECK(!memcmp(vertsA, vertsB, *(DWORD *)(fA + 0x14) * stride));
    }
    if (g_verbose) printf("  vertex weld: %llu corners, %llu matched an earlier vertex, %d through the stub\n", corners, matched, viaStub);
    CHECK_I(bad, 0);
    CHECK(matched > corners / 4);
    /* check mode: both run, agreement counted */
    memset(&g_weldStats, 0, sizeof g_weldStats);
    cfg.ld_fast_weld = 2;
    lf_weld_frame_init(fA, 12, vertsA);
    for (int k = 0; k < 12; k++) fA[0x58 + k] = (BYTE)k;
    weld_frame(fA);
    CHECK_I(g_weldStats.checked, 1); CHECK_I(g_weldStats.mismatches, 0);
    /* speed: 1 M corners through the stub and through the game's instructions, stride 40, a full bucket of 8 vertices
       that differ only in their last 4 bytes: a corner matching the last one (8 compares) and the first one (1) */
    if (g_verbose && lf_orig_block()) {
        cfg.ld_fast_weld = 1;
        for (int which = 0; which < 2; which++) {
            lf_weld_frame_init(fA, 40, vertsA);
            for (int s = 0; s < 8; s++) {
                for (int k = 0; k < 40; k++) vertsA[s * 40 + k] = (BYTE)(k * 7);
                memcpy(vertsA + s * 40 + 36, &s, 4);
            }
            memcpy(fA + 0x58, vertsA + (which ? 0 : 7 * 40), 40);
            DWORD sum = 0;
            for (int k = 0; k < 40; k++) sum += fA[0x58 + k];
            for (int s = 0; s < 8; s++) ((WORD *)(fA + 0x4d8))[(sum & 0x3ff) * 8 + s] = (WORD)s;
            *(DWORD *)(fA + 0x14) = 8;
            double ms[2];
            for (int k = 0; k < 2; k++) {
                LARGE_INTEGER t0, t1;
                lf_weld_src = fA; lf_weld_ret = lf_weld_back_n; lf_weld_reps = 1000000;
                lf_weld_entry = k ? (void *)lf_orig_block() : (void *)h_WeldStub;
                void *saveB = sh3fix_weld_back;
                sh3fix_weld_back = lf_weld_back_n;
                QueryPerformanceCounter(&t0);
                lf_weld_harness_n();
                QueryPerformanceCounter(&t1);
                sh3fix_weld_back = saveB;
                ms[k] = (t1.QuadPart - t0.QuadPart) * 1000.0 / g_qpf.QuadPart;
            }
            printf("  vertex weld 1 M corners, stride 40, match in slot %d: %.1f ms ours, %.1f ms the game's code\n",
                   which ? 0 : 7, ms[0], ms[1]);
        }
        sh3fix_weld_back = lf_weld_back;
    }
    cfg.ld_fast_weld = 1;
    memset(&g_weldStats, 0, sizeof g_weldStats);
    /* install on a fake Kernel: the jump written only over the known block */
    UINT_PTR saveK = g_kernel;
    g_kernel = (UINT_PTR)g_lfKernel;
    memcpy(g_lfKernel + KERNEL_WELD, k_weldBlock, sizeof k_weldBlock);
    memcpy(g_lfKernel + KERNEL_WELD_END, "\x8b\x4c\x24\x24\x8b\x44\x24\x10\x8b\x54\x24\x20", 12);
    CHECK_I(install_fast_weld(), 1);
    CHECK_I(g_lfKernel[KERNEL_WELD], 0xe9);
    LONG rel; memcpy(&rel, g_lfKernel + KERNEL_WELD + 1, 4);
    CHECK((UINT_PTR)g_lfKernel + KERNEL_WELD + 5 + (UINT_PTR)rel == (UINT_PTR)(void *)h_WeldStub);
    CHECK(sh3fix_weld_back == (void *)(g_lfKernel + KERNEL_WELD_END));
    CHECK(!memcmp(g_lfKernel + KERNEL_WELD + 5, k_weldBlock + 5, sizeof k_weldBlock - 5));
    CHECK_I(install_fast_weld(), 0);                  /* patched already: not recognised, left alone */
    g_kernel = saveK;
    sh3fix_weld_back = saveBack;
}

/* ---------- FastLoaderLookup: the model loader's FindByID calls (loading.c) ----------
   Fake sAutoLists (FNode from unit.c: vt, next, prevLink in pad, lo, hi) changed the way the loader changes them:
   nodes linked at the front, some get or change their ID right after linking (within the same Answer call), some are
   unlinked; lookups are compared with a plain search. */
static void ld_link_front(FNode **list, FNode *n) {
    n->next = *list;
    if (*list) (*list)->pad = (int)(UINT_PTR)&n->next;
    n->pad = (int)(UINT_PTR)list;
    *list = n;
}
static void ld_unlink(FNode *n) {
    FNode **link = (FNode **)(UINT_PTR)n->pad;
    *link = n->next;
    if (n->next) n->next->pad = (int)(UINT_PTR)link;
    n->pad = 0;
}
static void *__fastcall ld_rec_find(void *self, void *edx, DWORD lo, DWORD hi, BYTE deep) {
    (void)edx; rFB++; return ref_find((FNode *)self, lo, hi, deep);
}
TEST(t_loader_lookup) {
    SET_ORIG(o_FindByID, ld_rec_find);
    g_slbIndexing = 0; g_ldOff = 0; ld_reset(); memset(&g_ldStats, 0, sizeof g_ldStats);
    static FNode *lists[3];
    FNode *nodes[6000]; int nn = 0;
    for (int l = 0; l < 3; l++) {
        lists[l] = NULL;
        for (int i = 0; i < 500; i++) { FNode *n = fn_new(1 + lf_rand() % 3000, 1 + lf_rand() % 2); ld_link_front(&lists[l], n); nodes[nn++] = n; }
    }
    for (int mode = 1; mode <= 2; mode++) {
        cfg.ld_fast_loader = mode;
        g_ansDepth = 1; g_ansTid = GetCurrentThreadId();
        int bad = 0, lookups = 0;
        rFB = 0;
        for (int step = 0; step < 20000; step++) {
            unsigned op = lf_rand() % 100;
            FNode **L = &lists[lf_rand() % 3];
            if (op < 6 && nn < 6000) {                       /* a new object */
                FNode *n = fn_new(1 + lf_rand() % 3000, 1 + lf_rand() % 2);
                DWORD lo = n->lo, hi = n->hi;
                if (op < 2) n->lo = n->hi = 0;                /* ID set after linking */
                else if (op < 4) { n->lo = 1 + lf_rand() % 3000; }   /* a clone: the source's ID first */
                ld_link_front(L, n); nodes[nn++] = n;
                if (*L && lf_rand() % 2) { lookups++; if (h_FindByID((BYTE *)*L, NULL, lo, hi, 0) != (void *)ref_find(*L, lo, hi, 0)) bad++; }
                n->lo = lo; n->hi = hi;
            } else if (op < 9) {                              /* a deleted object (sometimes the first one) */
                FNode *n = (lf_rand() & 1) ? *L : nodes[lf_rand() % (unsigned)nn];
                if (n && n->pad) ld_unlink(n);
            } else if (op < 12) {                             /* the outermost Answer call returns */
                g_ansDepth = 0; ld_promote(); g_ansDepth = 1;
            } else if (*L) {
                DWORD lo = 1 + lf_rand() % 3100, hi = 1 + lf_rand() % 2;
                lookups++;
                if (h_FindByID((BYTE *)*L, NULL, lo, hi, 0) != (void *)ref_find(*L, lo, hi, 0)) bad++;
            }
        }
        g_ansDepth = 0; ld_promote();
        if (g_verbose) printf("  loader lookups mode %d: %d lookups, %d original searches, %u rebuilds, %u check differences\n",
                              mode, lookups, rFB, g_ldStats.rebuilds, g_ldStats.mismatches);
        CHECK_I(bad, 0);
        CHECK_I(g_ldStats.wrongMisses, 0);
        if (mode == 1) CHECK(rFB < lookups / 4);           /* most "not found" answers come from the index */
        else CHECK_I(g_ldStats.mismatches, 0);
        memset(&g_ldStats, 0, sizeof g_ldStats);
    }
    /* outside Answer, or deep, or a zero ID: the game's search */
    cfg.ld_fast_loader = 1; g_ansDepth = 0; rFB = 0;
    h_FindByID((BYTE *)lists[0], NULL, 5, 1, 0); CHECK_I(rFB, 1);
    g_ansDepth = 1; rFB = 0;
    h_FindByID((BYTE *)lists[0], NULL, 5, 1, 1); h_FindByID((BYTE *)lists[0], NULL, 0, 1, 0); CHECK_I(rFB, 2);
    g_ansDepth = 0;
    ld_reset();
}

/* ---------- reference: the TGA RLE row reader ---------- */
static void ref_tga_rle(TgaRle *st, BYTE *dst, int bpp, int count, const BYTE **src) {
    int total = bpp * count, pos = 0;
    if (total <= 0) return;
    for (;;) {
        if (st->pos < st->len) {
            int n = st->len - st->pos;
            if (total - pos < n) n = total - pos;
            for (int i = 0; i < n; i++) dst[pos + i] = st->buf[st->pos + i];
            st->pos += n; pos += n;
            if (st->pos >= st->len) { st->len = 0; st->pos = 0; }
            if (pos >= total) return;
        }
        int hdr = **src; (*src)++;
        int n = ((hdr & ~0x80) + 1) * bpp, end = pos + n;
        BYTE *t;
        if (end <= total) t = dst + pos;
        else { if (!st->buf) st->buf = (BYTE *)malloc((size_t)bpp * 128); t = st->buf; }
        if (hdr & 0x80) {
            for (int i = 0; i < bpp; i++) t[i] = (*src)[i];
            *src += bpp;
            for (int i = bpp; i < n; i += bpp) for (int k = 0; k < bpp; k++) t[i + k] = t[k];
        } else {
            for (int i = 0; i < n; i++) t[i] = (*src)[i];
            *src += n;
        }
        if (t == st->buf) st->len = n; else pos = end;
        if (pos >= total) return;
    }
}
static BYTE *lf_test_alloc(int size) { return (BYTE *)malloc((size_t)size); }

TEST(t_loadfast_tga_rle) {
    int bad = 0;
    for (int t = 0; t < 400; t++) {
        int bpp = 1 + (int)(lf_rand() % 4), w = 1 + (int)(lf_rand() % 300), h = 1 + (int)(lf_rand() % 20);
        /* an RLE stream covering w*h pixels: packets of 1..128 pixels, runs and raw, crossing rows */
        int pixels = w * h, sn = 0;
        BYTE *stream = (BYTE *)malloc((size_t)pixels * (bpp + 1) + 128 * 4 + 16);   /* + a last packet past the end */
        for (int left = pixels; left > 0;) {
            int k = 1 + (int)(lf_rand() % 128);
            if (k > left && (lf_rand() & 1)) k = left;   /* sometimes the last packet runs past the image, as in some files */
            int run = lf_rand() & 1;
            stream[sn++] = (BYTE)((run ? 0x80 : 0) | (k - 1));
            for (int i = 0; i < (run ? 1 : k) * bpp; i++) stream[sn++] = (BYTE)lf_rand();
            left -= k;
        }
        BYTE *a = (BYTE *)calloc((size_t)pixels * bpp, 1), *b = (BYTE *)calloc((size_t)pixels * bpp, 1);
        TgaRle sa = {0}, sb = {0};
        const BYTE *pa = stream, *pb = stream;
        for (int y = 0; y < h; y++) {
            ref_tga_rle(&sa, a + y * w * bpp, bpp, w, &pa);
            tga_rle_row(&sb, b + y * w * bpp, bpp, w, &pb, lf_test_alloc);
        }
        int same = !memcmp(a, b, (size_t)pixels * bpp) && pa == pb && sa.len == sb.len && sa.pos == sb.pos &&
                   (sa.buf != NULL) == (sb.buf != NULL) && (!sa.buf || !memcmp(sa.buf, sb.buf, (size_t)sa.len));
        if (!same && bad++ < 5) printf("  tga image %d (bpp %d, %dx%d) differs\n", t, bpp, w, h);
        free(sa.buf); free(sb.buf); free(a); free(b); free(stream);
    }
    CHECK_I(bad, 0);
}

/* ---------- reference: the pixel writer's conversion (FUN_1001b6f0) ---------- */
static void ref_px(DWORD df, int fmt, const BYTE *src, int x, int y, int w, int h, int pitch, const int *dataBytes, BYTE *bits, int bitsPitch) {
    unsigned r = 0, g = 0, b = 0, a = 0;
    for (int row = 0; row < h; row++) {
        BYTE *line = bits + (row + y) * bitsPitch;
        for (int col = x; col < x + w; col++) {
            switch (fmt) {
                case 0: r = src[0]; g = src[1]; b = src[2]; a = src[3]; src += 4; break;
                case 1: r = g = b = src[0]; a = 0xff; src += 1; break;
                case 4: b = src[0]; g = src[1]; r = src[2]; a = src[3]; src += 4; break;
                case 5: r = src[0]; g = src[1]; b = src[2]; a = 0xff; src += 3; break;
            }
            unsigned lum = g * 5 + b * 2 + r * 9;
            BYTE *p;
            switch (df) {
                case 0x14: p = line + col * 3; p[0] = (BYTE)b; p[1] = (BYTE)g; p[2] = (BYTE)r; break;
                case 0x15: case 0x16: p = line + col * 4; p[0] = (BYTE)b; p[1] = (BYTE)g; p[2] = (BYTE)r; p[3] = (BYTE)a; break;
                case 0x17: ((WORD *)line)[col] = (WORD)((((r >> 3) << 6 | g >> 2) << 5) | b >> 3); break;
                case 0x18: case 0x19: { unsigned al = df == 0x19 ? a >> 7 : 0;
                    ((WORD *)line)[col] = (WORD)((((al << 5 | r >> 3) << 5 | g >> 3) << 5) | b >> 3); break; }
                case 0x1a: case 0x1e: { unsigned al = df == 0x1a ? a >> 4 : 0;
                    ((WORD *)line)[col] = (WORD)((((al << 4 | r >> 4) << 4 | g >> 4) << 4) | b >> 4); break; }
                case 0x1c: line[col] = (BYTE)a; break;
                case 0x32: line[col] = (BYTE)(lum >> 4); break;
                case 0x33: line[col * 2] = (BYTE)(lum >> 4); line[col * 2 + 1] = (BYTE)a; break;
                case 0x34: line[col] = (BYTE)((lum >> 8) | (a & 0xf0)); break;
                case 0x3c: line[col * 2] = (BYTE)(r + 0x80); line[col * 2 + 1] = (BYTE)(g + 0x80); break;
                case 0x3f: p = line + col * 4; p[0] = (BYTE)(r + 0x80); p[1] = (BYTE)(g + 0x80); p[2] = (BYTE)(b + 0x80); p[3] = (BYTE)(a + 0x80); break;
            }
        }
        if (pitch != 0) { int skip = pitch - w; src += dataBytes[fmt] * (skip < 0 ? 0 : skip); }
    }
}
TEST(t_loadfast_pixels) {
    static const DWORD dfs[] = {0x14, 0x15, 0x16, 0x17, 0x18, 0x19, 0x1a, 0x1c, 0x1e, 0x32, 0x33, 0x34, 0x3c, 0x3f};
    static const int fmts[] = {0, 1, 4, 5};
    static const int dataBytes[8] = {4, 1, 2, 2, 4, 3, 2, 16};
    int bad = 0;
    for (int t = 0; t < 800; t++) {
        DWORD df = dfs[t % 14];
        int fmt = fmts[(t / 14) % 4];
        int W = 1 + (int)(lf_rand() % 70), H = 1 + (int)(lf_rand() % 20);
        int x = (int)(lf_rand() % (unsigned)W), y = (int)(lf_rand() % (unsigned)H);
        int w = (int)(lf_rand() % (unsigned)(W - x + 1)), h = (int)(lf_rand() % (unsigned)(H - y + 1));
        int pitch = (lf_rand() & 1) ? 0 : w + (int)(lf_rand() % 5) - 1;
        int bitsPitch = W * 4 + 8, sb = px_src_bytes(fmt);
        size_t srcSize = (size_t)(h + 1) * (size_t)(pitch > w ? pitch : w + 1) * 16 + 64;
        BYTE *src = (BYTE *)malloc(srcSize);
        for (size_t i = 0; i < srcSize; i++) src[i] = (BYTE)lf_rand();
        BYTE *a = (BYTE *)malloc((size_t)bitsPitch * H), *b = (BYTE *)malloc((size_t)bitsPitch * H);
        memset(a, 0x5a, (size_t)bitsPitch * H); memset(b, 0x5a, (size_t)bitsPitch * H);
        ref_px(df, fmt, src, x, y, w, h, pitch, dataBytes, a, bitsPitch);
        px_write(df, fmt, src, x, y, w, h, pitch, dataBytes[fmt], b, bitsPitch);
        (void)sb;
        if (memcmp(a, b, (size_t)bitsPitch * H) && bad++ < 5)
            printf("  pixels: target %#lx, DataFormat %d, %dx%d at %d,%d pitch %d differs\n", (unsigned long)df, fmt, w, h, x, y, pitch);
        free(src); free(a); free(b);
    }
    CHECK_I(bad, 0);
    CHECK(px_supported((D3DFORMAT)0x15));
    CHECK(!px_supported(D3DFMT_DXT1));
}
