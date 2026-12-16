/* memory.c tests ([Memory]): content hash, share table and the texture swap, the DXT1 format switch around the
   texture loader stub, mesh data counting, allocation owners and the low-fragmentation heap. Included by unit.c. */

/* A fake device texture: the methods memory.c and ex.c call (AddRef, Release, GetLevelCount, GetLevelDesc). */
typedef struct { IDirect3DTexture9 base; LONG refs; UINT w, h, levels; D3DFORMAT fmt; } MtTex;
static ULONG WINAPI mt_AddRef(IDirect3DTexture9 *t) { return (ULONG)++((MtTex *)t)->refs; }
static ULONG WINAPI mt_Release(IDirect3DTexture9 *t) { return (ULONG)--((MtTex *)t)->refs; }
static DWORD WINAPI mt_LevelCount(IDirect3DTexture9 *t) { return ((MtTex *)t)->levels; }
static HRESULT WINAPI mt_LevelDesc(IDirect3DTexture9 *t, UINT l, D3DSURFACE_DESC *d) {
    MtTex *m = (MtTex *)t;
    memset(d, 0, sizeof *d);
    d->Format = m->fmt; d->Width = m->w >> l; d->Height = m->h >> l;
    return D3D_OK;
}
static IDirect3DTexture9Vtbl g_mtVt;
static void mt_init(MtTex *m, UINT w, UINT h, UINT levels, D3DFORMAT f) {
    g_mtVt.AddRef = mt_AddRef; g_mtVt.Release = mt_Release; g_mtVt.GetLevelCount = mt_LevelCount; g_mtVt.GetLevelDesc = mt_LevelDesc;
    memset(m, 0, sizeof *m);
    m->base.lpVtbl = &g_mtVt; m->refs = 1; m->w = w; m->h = h; m->levels = levels; m->fmt = f;
}
/* A fake sTexture with its device block. */
static BYTE *mt_stex(IDirect3DTexture9 *dev, int created) {
    BYTE *t = calloc(1, 0x60), *blk = calloc(1, 0x28);
    FIELD(blk, 0, IDirect3DTexture9 *) = dev;
    FIELD(t, TEXO_DEVBLK, BYTE *) = blk;
    FIELD(t, TEXO_CREATED, BYTE) = (BYTE)created;
    FIELD(t, TEXO_DATAFMT, int) = 2;
    return t;
}
static void mt_stex_free(BYTE *t) { free(FIELD(t, TEXO_DEVBLK, BYTE *)); free(t); }

TEST(t_mem_hash) {
    enum { W = 64, H = 8 };
    BYTE *a = malloc(256 * H), *b = malloc(512 * H);
    for (int y = 0; y < H; y++)
        for (int x = 0; x < 256; x++) a[y * 256 + x] = (BYTE)(x * 7 + y * 13);
    memset(b, 0xcd, 512 * H);   /* other pitch, different padding */
    for (int y = 0; y < H; y++) memcpy(b + y * 512, a + y * 256, 256);
    DWORD ha[4] = {0}, hb[4] = {0}, hc[4] = {0};
    mem_hash_level(a, 256, W, H, D3DFMT_A8R8G8B8, 0, ha);
    mem_hash_level(b, 512, W, H, D3DFMT_A8R8G8B8, 0, hb);
    CHECK(!memcmp(ha, hb, sizeof ha));
    b[3 * 512 + 100] ^= 1;   /* one bit */
    mem_hash_level(b, 512, W, H, D3DFMT_A8R8G8B8, 0, hc);
    CHECK(memcmp(ha, hc, sizeof ha) != 0);
    CHECK(ha[0] != hc[0] && ha[1] != hc[1] && ha[2] != hc[2] && ha[3] != hc[3]);
    /* the level is in the seed, and the sum doesn't depend on the order of the levels */
    DWORD l0[4] = {0}, l1[4] = {0}, s01[4] = {0}, s10[4] = {0};
    mem_hash_level(a, 256, W, H, D3DFMT_A8R8G8B8, 0, l0);
    mem_hash_level(a, 256, W, H, D3DFMT_A8R8G8B8, 1, l1);
    CHECK(memcmp(l0, l1, sizeof l0) != 0);
    mem_hash_level(a, 256, W, H, D3DFMT_A8R8G8B8, 0, s01); mem_hash_level(a, 128, W / 2, H / 2, D3DFMT_A8R8G8B8, 1, s01);
    mem_hash_level(a, 128, W / 2, H / 2, D3DFMT_A8R8G8B8, 1, s10); mem_hash_level(a, 256, W, H, D3DFMT_A8R8G8B8, 0, s10);
    CHECK(!memcmp(s01, s10, sizeof s01));
    /* DXT1 8x8: 2 block rows of 16 bytes; bytes past them don't count */
    DWORD d1[4] = {0}, d2[4] = {0};
    BYTE dx[64];
    memcpy(dx, a, 64);
    mem_hash_level(dx, 32, 8, 8, D3DFMT_DXT1, 0, d1);
    for (int y = 0; y < 2; y++) memset(dx + y * 32 + 16, 0x55, 16);
    mem_hash_level(dx, 32, 8, 8, D3DFMT_DXT1, 0, d2);
    CHECK(!memcmp(d1, d2, sizeof d1));
    dx[32] ^= 0x80;   /* first byte of block row 1 */
    memset(d2, 0, sizeof d2);
    mem_hash_level(dx, 32, 8, 8, D3DFMT_DXT1, 0, d2);
    CHECK(memcmp(d1, d2, sizeof d1) != 0);
    /* R5G6B5 of odd width: 3 pixels = 6 bytes per row (word + tail bytes) */
    DWORD r1[4] = {0}, r2[4] = {0};
    BYTE rg[16] = {1, 2, 3, 4, 5, 6, 9, 9, 7, 8, 9, 10, 11, 12, 9, 9};
    mem_hash_level(rg, 8, 3, 2, D3DFMT_R5G6B5, 0, r1);
    rg[6] = rg[7] = rg[14] = rg[15] = 0;
    mem_hash_level(rg, 8, 3, 2, D3DFMT_R5G6B5, 0, r2);
    CHECK(!memcmp(r1, r2, sizeof r1));
    free(a); free(b);
}

/* ExTex fields as ex.c's unlock leaves them after every level was hashed. */
static void mt_hashed(MtTex *m, DWORD h0) {
    EnterCriticalSection(&g_extCs);
    ExTex *e = ext_find(&m->base);
    if (e) { e->hashed = (1u << e->levels) - 1; e->hash[0] = h0; e->hash[1] = 1; e->hash[2] = 2; e->hash[3] = 3; }
    LeaveCriticalSection(&g_extCs);
}
static void mt_unregister(MtTex *m) {
    EnterCriticalSection(&g_extCs);
    ExTex *e = ext_find(&m->base);
    if (e) ext_remove(e);
    LeaveCriticalSection(&g_extCs);
}
TEST(t_mem_share) {
    if (!g_sh) { InitializeCriticalSection(&g_shCs); g_sh = (ShEnt *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, SH_CAP * sizeof(ShEnt)); }
    memset(g_sh, 0, SH_CAP * sizeof(ShEnt)); g_shUsed = g_shTombs = 0; memset(&g_shs, 0, sizeof g_shs);
    g_shareOn = 1; g_exHash = 1;
    LONG n0 = g_extN;
    MtTex A, B, C, D;
    mt_init(&A, 64, 64, 7, D3DFMT_DXT1); mt_init(&B, 64, 64, 7, D3DFMT_DXT1);
    mt_init(&C, 64, 64, 7, D3DFMT_DXT1); mt_init(&D, 64, 64, 7, D3DFMT_DXT1);
    CHECK(ext_add(&A.base, 64, 64, D3DFMT_DXT1) && ext_add(&B.base, 64, 64, D3DFMT_DXT1));
    CHECK(ext_add(&C.base, 64, 64, D3DFMT_DXT1) && ext_add(&D.base, 64, 64, D3DFMT_DXT1));
    /* no digest until every level is hashed; none after a partial write */
    ExDigest dg;
    CHECK_I(ex_tex_digest(&A.base, &dg), 0);
    mt_hashed(&A, 0xabc); mt_hashed(&B, 0xabc); mt_hashed(&C, 0xdef); mt_hashed(&D, 0xabc);
    CHECK_I(ex_tex_digest(&A.base, &dg), 1);
    CHECK(dg.w == 64 && dg.levels == 7 && dg.hash[0] == 0xabc && dg.bytes > 2048);
    BYTE *ta = mt_stex(&A.base, 1), *tb = mt_stex(&B.base, 1), *tc = mt_stex(&C.base, 1), *td = mt_stex(&D.base, 1);
    sh3fix_tex_after(ta, 1);                                   /* first: remembered */
    CHECK_I(g_shs.inserted, 1); CHECK_I(g_shUsed, 1);
    EnterCriticalSection(&g_extCs);
    CHECK(ext_find(&A.base) && ext_find(&A.base)->inShare);
    LeaveCriticalSection(&g_extCs);
    sh3fix_tex_after(tb, 1);                                   /* identical: gets A, B released */
    CHECK(FIELD(FIELD(tb, TEXO_DEVBLK, BYTE *), 0, IDirect3DTexture9 *) == &A.base);
    CHECK_I(A.refs, 2); CHECK_I(B.refs, 0);
    CHECK_I(g_shs.shared, 1); CHECK(g_shs.saved == dg.bytes);
    sh3fix_tex_after(tc, 1);                                   /* other content: its own */
    CHECK(FIELD(FIELD(tc, TEXO_DEVBLK, BYTE *), 0, IDirect3DTexture9 *) == &C.base);
    CHECK_I(g_shUsed, 2);
    sh3fix_tex_after(ta, 0);                                   /* the loader failed: nothing */
    CHECK_I(g_shs.shared, 1);
    /* A's last reference goes: out of the table; D (same content) is then kept as the new one */
    mem_texture_gone(&A.base, dg.hash);
    CHECK_I(g_shUsed, 1); CHECK_I(g_shTombs, 1);
    sh3fix_tex_after(td, 1);
    CHECK(FIELD(FIELD(td, TEXO_DEVBLK, BYTE *), 0, IDirect3DTexture9 *) == &D.base);
    CHECK_I(g_shUsed, 2); CHECK_I(g_shTombs, 0);              /* D took the tombstone's slot */
    /* render targets, cube maps and not-created textures are left alone */
    BYTE *tr = mt_stex(&B.base, 1);
    FIELD(tr, TEXO_DATAFMT, int) = 6;
    sh3fix_tex_after(tr, 1);
    FIELD(tr, TEXO_DATAFMT, int) = 2; FIELD(tr, TEXO_TYPE, int) = 2;
    sh3fix_tex_after(tr, 1);
    CHECK_I(g_shs.nohash, 0); CHECK_I(g_shs.shared, 1);
    mt_stex_free(tr);
    /* one-level textures with the same content (blank video or drawing surfaces) are never shared */
    MtTex S1, S2;
    mt_init(&S1, 256, 256, 1, D3DFMT_R5G6B5); mt_init(&S2, 256, 256, 1, D3DFMT_R5G6B5);
    CHECK(ext_add(&S1.base, 256, 256, D3DFMT_R5G6B5) && ext_add(&S2.base, 256, 256, D3DFMT_R5G6B5));
    mt_hashed(&S1, 0x777); mt_hashed(&S2, 0x777);
    BYTE *ts1 = mt_stex(&S1.base, 1), *ts2 = mt_stex(&S2.base, 1);
    sh3fix_tex_after(ts1, 1); sh3fix_tex_after(ts2, 1);
    CHECK(FIELD(FIELD(ts2, TEXO_DEVBLK, BYTE *), 0, IDirect3DTexture9 *) == &S2.base);
    CHECK_I(S1.refs, 1); CHECK_I(S2.refs, 1);
    CHECK_I(g_shs.single, 2); CHECK_I(g_shs.shared, 1); CHECK_I(g_shUsed, 2);
    mt_unregister(&S1); mt_unregister(&S2); mt_stex_free(ts1); mt_stex_free(ts2);
    /* a texture written in parts has no digest */
    EnterCriticalSection(&g_extCs);
    ext_find(&C.base)->hashBad = 1;
    LeaveCriticalSection(&g_extCs);
    CHECK_I(ex_tex_digest(&C.base, &dg), 0);
    CHECK_I(ex_tex_rewritten(&C.base), 1);
    CHECK_I(ex_tex_rewritten(&D.base), 0);
    mem_report("test");
    /* many inserts and removals: the table rebuilds without its tombstones and finds every live entry */
    memset(g_sh, 0, SH_CAP * sizeof(ShEnt)); g_shUsed = g_shTombs = 0;
    static MtTex many[12000];
    ExDigest x = {64, 64, 7, D3DFMT_DXT1, {0, 0, 0, 0}, 0};
    for (int i = 0; i < 12000; i++) { x.hash[0] = (DWORD)i * 0x9e3779b1u; x.hash[1] = i; CHECK(sh_insert(&x, &many[i].base)); }
    for (int i = 0; i < 12000; i += 2) { DWORD h[4] = {(DWORD)i * 0x9e3779b1u, (DWORD)i, 0, 0}; mem_texture_gone(&many[i].base, h); }
    CHECK_I(g_shUsed, 6000); CHECK_I(g_shTombs, 6000);
    static MtTex more[3000];
    for (int i = 0; i < 3000; i++) { x.hash[0] = (DWORD)(i + 20000) * 0x9e3779b1u; x.hash[1] = i + 20000; CHECK(sh_insert(&x, &more[i].base)); }
    CHECK_I(g_shUsed, 9000);
    CHECK_I(g_shTombs, 0);                                     /* rebuilt on the way */
    int found = 0;
    for (int i = 1; i < 12000; i += 2) { x.hash[0] = (DWORD)i * 0x9e3779b1u; x.hash[1] = i; ShEnt *e = sh_find(&x); found += e && e->t == &many[i].base; }
    for (int i = 0; i < 3000; i++) { x.hash[0] = (DWORD)(i + 20000) * 0x9e3779b1u; x.hash[1] = i + 20000; ShEnt *e = sh_find(&x); found += e && e->t == &more[i].base; }
    CHECK_I(found, 9000);
    x.hash[0] = 0; x.hash[1] = 0;
    CHECK(sh_find(&x) == NULL);                                /* removed entry 0 */
    memset(g_sh, 0, SH_CAP * sizeof(ShEnt)); g_shUsed = g_shTombs = 0;
    mt_unregister(&A); mt_unregister(&B); mt_unregister(&C); mt_unregister(&D);
    CHECK_I(g_extN, n0);
    mt_stex_free(ta); mt_stex_free(tb); mt_stex_free(tc); mt_stex_free(td);
    g_shareOn = 0; g_exHash = 0;
}

/* The texture loader stub: a fake loader that records the format table entry it sees and marks the texture made. */
DWORD *mt_row_ptr __asm__("mt_row_ptr");
DWORD mt_seen_fmt __asm__("mt_seen_fmt");
DWORD mt_seen_edi __asm__("mt_seen_edi");
void mt_fake_loader(void) __asm__("mt_fake_loader");
__attribute__((naked, used)) void mt_fake_loader(void) {
    __asm__ volatile (".intel_syntax noprefix\n"
                      "mov dword ptr [mt_seen_edi], edi\n"
                      "mov eax, dword ptr [mt_row_ptr]\n"
                      "mov eax, dword ptr [eax+4]\n"
                      "mov dword ptr [mt_seen_fmt], eax\n"
                      "mov byte ptr [edi+0x50], 1\n"
                      "mov eax, 0x12345601\n"
                      "ret\n"
                      ".att_syntax\n");
}
/* Calls the stub with the texture in EDI; returns EAX, *ediAfter = EDI after the call. */
static DWORD mt_call_stub(BYTE *t, DWORD *ediAfter) {
    DWORD r, e;
    void *stub = (void *)h_TexCreateStub;
    __asm__ volatile ("pushl %%edi\n\t"
                      "movl %%edx, %%edi\n\t"
                      "call *%%ebx\n\t"
                      "movl %%edi, %%ecx\n\t"
                      "popl %%edi\n\t"
                      : "=a"(r), "=c"(e), "+d"(t), "+b"(stub) : : "memory");
    *ediAfter = e;
    return r;
}
TEST(t_mem_compress) {
    DWORD row[3] = {0, D3DFMT_R5G6B5, D3DFMT_R5G6B5};
    g_texRow0 = row; mt_row_ptr = row;
    memset(&g_cp, 0, sizeof g_cp);
    cfg.mem_compress_plain = 1;
    MtTex dev;
    mt_init(&dev, 128, 128, 8, D3DFMT_DXT1);
    BYTE *t = mt_stex(&dev.base, 0);
    FIELD(t, TEXO_FORMAT, DWORD) = 1; FIELD(t, TEXO_FLAGS, DWORD) = 4;   /* kind 1, mipmapped */
    sh3fix_tex_before(t);
    CHECK_I(row[1], D3DFMT_DXT1); CHECK_I(row[2], D3DFMT_DXT1);
    sh3fix_tex_after(t, 1);
    CHECK_I(row[1], D3DFMT_R5G6B5); CHECK_I(row[2], D3DFMT_R5G6B5);
    CHECK_I(g_cp.n, 1);
    CHECK_I(g_cp.saved, 128 * 128 * 3 / 2 + 128 * 128 * 3 / 2 / 3);
    /* the loader made something else (too small for DXT): restored, not counted */
    dev.fmt = D3DFMT_R5G6B5;
    sh3fix_tex_before(t); sh3fix_tex_after(t, 1);
    CHECK_I(row[1], D3DFMT_R5G6B5); CHECK_I(g_cp.n, 1);
    /* left alone: no mipmaps, colour key, compression bit, other kinds, render targets, cube maps, made already */
    struct { DWORD fmt, flags; int df, type, created; } skip[] = {
        {1, 0, 2, 0, 0}, {1, 4 | 0x40, 2, 0, 0}, {0x81, 4, 2, 0, 0}, {3, 4, 2, 0, 0}, {2, 4, 6, 0, 0}, {2, 4, 3, 0, 0},
        {2, 4, 2, 2, 0}, {2, 4, 2, 0, 1}};
    for (unsigned i = 0; i < sizeof skip / sizeof skip[0]; i++) {
        FIELD(t, TEXO_FORMAT, DWORD) = skip[i].fmt; FIELD(t, TEXO_FLAGS, DWORD) = skip[i].flags;
        FIELD(t, TEXO_DATAFMT, int) = skip[i].df; FIELD(t, TEXO_TYPE, int) = skip[i].type; FIELD(t, TEXO_CREATED, BYTE) = (BYTE)skip[i].created;
        sh3fix_tex_before(t);
        CHECK_I(row[1], D3DFMT_R5G6B5);
        sh3fix_tex_after(t, 1);
    }
    /* kind 2, mipmapped */
    FIELD(t, TEXO_FORMAT, DWORD) = 2; FIELD(t, TEXO_FLAGS, DWORD) = 4; FIELD(t, TEXO_DATAFMT, int) = 2;
    FIELD(t, TEXO_TYPE, int) = 0; FIELD(t, TEXO_CREATED, BYTE) = 0;
    sh3fix_tex_before(t);
    CHECK_I(row[2], D3DFMT_DXT1);
    sh3fix_tex_after(t, 1);
    /* a table that isn't R5G6B5 any more (another patch) is not touched */
    row[1] = D3DFMT_A8R8G8B8;
    sh3fix_tex_before(t);
    CHECK_I(row[1], D3DFMT_A8R8G8B8); CHECK_I(row[2], D3DFMT_R5G6B5);
    sh3fix_tex_after(t, 1);
    row[1] = D3DFMT_R5G6B5;
    /* through the naked stub: the loader gets the texture in EDI and sees DXT1; EAX and EDI come back unchanged */
    sh3fix_tex_orig = (void *)mt_fake_loader;
    FIELD(t, TEXO_CREATED, BYTE) = 0;
    mt_seen_fmt = 0; mt_seen_edi = 0;
    DWORD edi = 0, r = mt_call_stub(t, &edi);
    CHECK_I(r, 0x12345601);
    CHECK(edi == (DWORD)(UINT_PTR)t);
    CHECK(mt_seen_edi == (DWORD)(UINT_PTR)t);
    CHECK_I(mt_seen_fmt, D3DFMT_DXT1);
    CHECK_I(FIELD(t, TEXO_CREATED, BYTE), 1);
    CHECK_I(row[1], D3DFMT_R5G6B5);
    mem_report("test");
    mt_stex_free(t);
    g_texRow0 = NULL; sh3fix_tex_orig = NULL;
}

/* MeshData: CreateDrawList's recorder drops the normals, as a draw list builder that frees them would. */
static int g_mtCdlCalls;
static void __fastcall rec_CreateDrawList(BYTE *g, void *edx, BYTE a, BYTE b, BYTE c, BYTE d) {
    (void)edx; (void)a; (void)b; (void)c; (void)d;
    g_mtCdlCalls++;
    FIELD(g, 0x3c, void *) = NULL;
}
TEST(t_mem_mesh) {
    cfg.mem_mesh_data = 1;
    memset(&g_md, 0, sizeof g_md);
    SET_ORIG(o_CreateDrawList, rec_CreateDrawList);
    BYTE *g = calloc(1, 0xac), *copy = calloc(1, 0xac);
    FIELD(g, 0x28, LONG) = 100; FIELD(g, 0x2c, LONG) = 50; FIELD(g, 0x30, LONG) = 120;
    for (int i = 0; i < MD_N; i++) FIELD(g, k_mdOff[i], void *) = (void *)(UINT_PTR)(0x1000 + i * 0x10);
    h_CreateDrawList(g, NULL, 1, 0, 0, 0);
    CHECK_I(g_mtCdlCalls, 1);
    CHECK_I(g_md.meshes, 1);
    CHECK_I(g_md.b[MD_VERT], 1200); CHECK_I(g_md.b[MD_NORM], 1200); CHECK_I(g_md.b[MD_FACE], 800);
    CHECK_I(g_md.b[MD_UV], 960); CHECK_I(g_md.b[MD_COL], 400);
    CHECK_I(g_md.kept, 1200 + 800 + 960 + 400);                /* the normals went */
    h_CreateDrawList(g, NULL, 1, 0, 0, 0);                     /* again: not counted twice */
    CHECK_I(g_md.meshes, 1); CHECK_I(g_md.again, 1);
    /* a copy owning its vertices/normals/faces (bit 0) but not its texture coordinates; colours are its source's */
    memcpy(copy, g, 0xac);
    FIELD(copy, 0x3c, void *) = (void *)0x2000;
    FIELD(copy, 0x98, void *) = g; FIELD(copy, 0xa6, BYTE) = 1;
    h_CreateDrawList(copy, NULL, 0, 0, 0, 0);
    CHECK_I(g_md.meshes, 2); CHECK_I(g_md.copies, 1);
    CHECK_I(g_md.b[MD_UV], 960); CHECK_I(g_md.b[MD_COL], 400); CHECK_I(g_md.b[MD_VERT], 2400);
    /* nonsense counts: passed on, not counted */
    BYTE *bad = calloc(1, 0xac);
    FIELD(bad, 0x28, LONG) = -5;
    h_CreateDrawList(bad, NULL, 0, 0, 0, 0);
    CHECK_I(g_md.meshes, 2); CHECK_I(g_mtCdlCalls, 4);
    md_report("test");
    CHECK_I(g_md.meshes, 0); CHECK_I(g_mdSeenN, 0);
    h_CreateDrawList(g, NULL, 1, 0, 0, 0);                     /* a new load counts it again */
    CHECK_I(g_md.meshes, 1);
    memset(&g_md, 0, sizeof g_md); memset(g_mdSeen, 0, MD_CAP * sizeof(UINT_PTR)); g_mdSeenN = 0;
    free(g); free(copy); free(bad);
}

/* Owners: the hooks keep the owner per allocation base and forget it on release. */
static LONG NTAPI mt_NtAlloc(HANDLE p, PVOID *b, ULONG_PTR z, PSIZE_T s, ULONG t, ULONG pr) {
    (void)p; (void)z; (void)s; (void)t; (void)pr;
    *b = (PVOID)0x12340000;
    return 0;
}
static LONG NTAPI mt_NtAllocFail(HANDLE p, PVOID *b, ULONG_PTR z, PSIZE_T s, ULONG t, ULONG pr) {
    (void)p; (void)b; (void)z; (void)s; (void)t; (void)pr;
    return (LONG)0xc0000017;   /* STATUS_NO_MEMORY */
}
static LONG NTAPI mt_NtFree(HANDLE p, PVOID *b, PSIZE_T s, ULONG t) { (void)p; (void)b; (void)s; (void)t; return 0; }
static LONG NTAPI mt_NtAllocEx(HANDLE p, PVOID *b, PSIZE_T s, ULONG t, ULONG pr, void *x, ULONG n) {
    (void)p; (void)s; (void)t; (void)pr; (void)x; (void)n;
    *b = (PVOID)0x22220000;
    return 0;
}
static LONG NTAPI mt_NtMap(HANDLE sec, HANDLE p, PVOID *b, ULONG_PTR z, SIZE_T c, PLARGE_INTEGER o, PSIZE_T v, DWORD i, ULONG t, ULONG pr) {
    (void)sec; (void)p; (void)z; (void)c; (void)o; (void)v; (void)i; (void)t; (void)pr;
    *b = (PVOID)0x33330000;
    return 0;
}
static LONG NTAPI mt_NtMapEx(HANDLE sec, HANDLE p, PVOID *b, PLARGE_INTEGER o, PSIZE_T v, ULONG t, ULONG pr, void *x, ULONG n) {
    (void)sec; (void)p; (void)o; (void)v; (void)t; (void)pr; (void)x; (void)n;
    *b = (PVOID)0x44440000;
    return 0;
}
static LONG NTAPI mt_NtUnmap(HANDLE p, PVOID b) { (void)p; (void)b; return 0; }
static LONG NTAPI mt_NtUnmapEx(HANDLE p, PVOID b, ULONG f) { (void)p; (void)b; (void)f; return 0; }
TEST(t_mem_owners) {
    cfg.mem_owners = 1;
    g_moCaller = (DWORD *)VirtualAlloc(NULL, MO_SLOTS * (sizeof(DWORD) + 1), MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    g_moKind = (BYTE *)(g_moCaller + MO_SLOTS);
    memset(g_moMod, 0, sizeof g_moMod);
    o_NtAlloc = mt_NtAlloc; o_NtFree = mt_NtFree;
    PVOID b = NULL; SIZE_T sz = 0x10000;
    CHECK_I(h_NtAlloc(GetCurrentProcess(), &b, 0, &sz, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE), 0);
    CHECK_I(g_moKind[0x1234], MOK_OTHER);                      /* called directly, not from ntdll or VirtualAlloc */
    CHECK(g_moCaller[0x1234] >= g_testLo && g_moCaller[0x1234] < g_testHi);
    /* the caller in "KernelBase": VirtualAlloc */
    g_moMod[1][0] = g_testLo; g_moMod[1][1] = g_testHi;
    h_NtAlloc(GetCurrentProcess(), &b, 0, &sz, MEM_RESERVE, PAGE_READWRITE);
    CHECK_I(g_moKind[0x1234], MOK_VALLOC);
    /* in "ntdll": heap growth */
    memset(g_moMod, 0, sizeof g_moMod);
    g_moMod[0][0] = g_testLo; g_moMod[0][1] = g_testHi;
    h_NtAlloc(GetCurrentProcess(), &b, 0, &sz, MEM_RESERVE, PAGE_READWRITE);
    CHECK_I(g_moKind[0x1234], MOK_HEAP);
    /* commits, other processes and failures change nothing */
    g_moKind[0x1234] = MOK_BEFORE;
    h_NtAlloc(GetCurrentProcess(), &b, 0, &sz, MEM_COMMIT, PAGE_READWRITE);
    h_NtAlloc((HANDLE)0x1234, &b, 0, &sz, MEM_RESERVE, PAGE_READWRITE);
    o_NtAlloc = mt_NtAllocFail;
    h_NtAlloc(GetCurrentProcess(), &b, 0, &sz, MEM_RESERVE, PAGE_READWRITE);
    CHECK_I(g_moKind[0x1234], MOK_BEFORE);
    /* release forgets it; decommit doesn't */
    b = (PVOID)0x12340000;
    h_NtFree(GetCurrentProcess(), &b, &sz, MEM_DECOMMIT);
    CHECK_I(g_moKind[0x1234], MOK_BEFORE);
    h_NtFree(GetCurrentProcess(), &b, &sz, MEM_RELEASE);
    CHECK_I(g_moKind[0x1234], MOK_NONE); CHECK_I(g_moCaller[0x1234], 0);
    /* VirtualAlloc2 and mapped views: their own kinds, whatever the caller; unmapping forgets them */
    o_NtAllocEx = mt_NtAllocEx; o_NtMap = mt_NtMap; o_NtMapEx = mt_NtMapEx; o_NtUnmap = mt_NtUnmap; o_NtUnmapEx = mt_NtUnmapEx;
    h_NtAllocEx(GetCurrentProcess(), &b, &sz, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE, NULL, 0);
    CHECK_I(g_moKind[0x2222], MOK_EX);
    h_NtAllocEx(GetCurrentProcess(), &b, &sz, MEM_COMMIT, PAGE_READWRITE, NULL, 0);   /* commit only: no new region */
    CHECK_I(g_moKind[0x2222], MOK_EX);
    LARGE_INTEGER off = {{0, 0}};
    h_NtMap((HANDLE)8, GetCurrentProcess(), &b, 0, 0, &off, &sz, 1, 0, PAGE_READONLY);
    CHECK_I(g_moKind[0x3333], MOK_MAP);
    h_NtMapEx((HANDLE)8, GetCurrentProcess(), &b, &off, &sz, 0, PAGE_READONLY, NULL, 0);
    CHECK_I(g_moKind[0x4444], MOK_MAP);
    h_NtMap((HANDLE)8, (HANDLE)0x1234, &b, 0, 0, &off, &sz, 1, 0, PAGE_READONLY);   /* another process: b unchanged */
    h_NtUnmap(GetCurrentProcess(), (PVOID)0x33330000);
    h_NtUnmapEx(GetCurrentProcess(), (PVOID)0x44440000, 0);
    CHECK_I(g_moKind[0x3333], MOK_NONE); CHECK_I(g_moKind[0x4444], MOK_NONE);
    h_NtUnmap((HANDLE)0x1234, (PVOID)0x22220000);                                     /* another process: kept */
    CHECK_I(g_moKind[0x2222], MOK_EX);
    o_NtAllocEx = NULL; o_NtMap = NULL; o_NtMapEx = NULL; o_NtUnmap = NULL; o_NtUnmapEx = NULL;
    /* D3D call measuring: only during loads, nested calls count for the outer one, growth lands in its kind */
    g_memTrack = 1; g_memInLoad = 0;
    CHECK(mem_track_begin() < 0);
    g_memInLoad = 1;
    for (int i = 0; i < MT_N; i++) { g_mtSum[i] = 0; g_mtCalls[i] = 0; }
    LONGLONG outer = mem_track_begin();
    CHECK(outer >= 0);
    LONGLONG inner = mem_track_begin();
    CHECK(inner < 0);
    void *grow = VirtualAlloc(NULL, 8 << 20, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    mem_track_end(MT_TEX_LOCK, inner);                         /* ignored */
    mem_track_end(MT_VB_CREATE, outer);
    CHECK_I(g_mtCalls[MT_VB_CREATE], 1); CHECK_I(g_mtCalls[MT_TEX_LOCK], 0);
    CHECK(g_mtSum[MT_VB_CREATE] >= (8 << 20));
    CHECK(mem_track_begin() >= 0);                             /* the guard was released */
    mem_track_end(MT_N, 0);                                    /* bad kind: releases the guard, counts nothing */
    CHECK(mem_track_begin() >= 0);
    mem_track_end(MT_IB_LOCK, mem_private_now());
    mt_report("test");
    CHECK_I(g_mtCalls[MT_VB_CREATE], 0);
    VirtualFree(grow, 0, MEM_RELEASE);
    g_memTrack = 0; g_memInLoad = 0;
    /* the report walks the real address space: everything here was made "before SH3Fix" or without a hook */
    memset(g_moMod, 0, sizeof g_moMod);
    mo_mark_existing();
    mo_report("test");
    VirtualFree(g_moCaller, 0, MEM_RELEASE);
    g_moCaller = NULL; g_moKind = NULL; o_NtAlloc = NULL; o_NtFree = NULL;
}

TEST(t_mem_lfh) {
    cfg.mem_lfh = 1;
    HANDLE h = HeapCreate(0, 0, 0);
    mem_lfh("test");
    ULONG v = 0;
    HeapQueryInformation(h, HeapCompatibilityInformation, &v, sizeof v, NULL);
    CHECK_I(v, 2);
    HeapDestroy(h);
}
