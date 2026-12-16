// shaders.c - [Shaders]: the game's own vertex and pixel shaders replaced by files from a folder.
//
// The game has about a dozen small shaders (clouds, ship wake, particles, water, reflection clipping), assembled by
// Kernel.dll from text inside its files. Each one is recognised by a 64-bit FNV-1a hash of its bytecode (comments left
// out), so a file keeps fitting as long as the game file that holds the shader doesn't change. Custom=1 looks in Folder
// for, in this order,
//     vs_<hash>.hlsl / ps_<hash>.hlsl   HLSL, entry point main, compiled for vs_2_0 / ps_2_0 or for the model named in a
//                                       line "// target: ps_2_b" near the top; #include works relative to the file
//     vs_<hash>.asm  / ps_<hash>.asm    shader assembly (what Dump writes)
//     vs_<hash>.cso  / ps_<hash>.cso    compiled bytecode
// and creates that shader in place of the game's. The game goes on setting the same constants, textures and vertex
// data, so a replacement has to read them where the original does. Anything wrong with a file (syntax, wrong kind,
// refused by the driver) is logged and the game's shader is used.
// Dump=1 writes each shader the game creates to Folder\dump as assembly, the starting point for a replacement.
// Compiler, assembler and disassembler are Windows' own d3dcompiler_47.dll, loaded on first use.
// SH3Fix's own shaders don't come through here (shaders_create_own_ps, particles_create_shader).
#include "sh3fix.h"
#include <math.h>

typedef struct CsBlob CsBlob;                 /* ID3DBlob */
typedef struct {
    HRESULT (WINAPI *QueryInterface)(CsBlob *, const void *, void **);
    ULONG (WINAPI *AddRef)(CsBlob *);
    ULONG (WINAPI *Release)(CsBlob *);
    void *(WINAPI *GetBufferPointer)(CsBlob *);
    SIZE_T (WINAPI *GetBufferSize)(CsBlob *);
} CsBlobVtbl;
struct CsBlob { const CsBlobVtbl *vt; };
typedef HRESULT (WINAPI *CsCompileFn)(const void *, SIZE_T, const char *, const void *, void *, const char *, const char *, UINT, UINT, CsBlob **, CsBlob **);
typedef HRESULT (WINAPI *CsAssembleFn)(const void *, SIZE_T, const char *, const void *, void *, UINT, CsBlob **, CsBlob **);
typedef HRESULT (WINAPI *CsDisasmFn)(const void *, SIZE_T, UINT, const char *, CsBlob **);
static CsCompileFn g_csCompile;
static CsAssembleFn g_csAssemble;
static CsDisasmFn g_csDisasm;
static int g_csLoaded;

#define CS_MAX 128
#define CS_MAX_TOKENS 65536
#define CS_MAX_FILE (1024 * 1024)
#define CS_STANDARD_INCLUDE ((void *)1)       /* D3D_COMPILE_STANDARD_FILE_INCLUDE */
#define CS_OPTIMIZE (1u << 15)                /* D3DCOMPILE_OPTIMIZATION_LEVEL3 */
typedef struct { unsigned long long hash; int pixel; DWORD *code; } CsEntry;   /* code: the replacement, NULL = the game's */
static CsEntry g_cs[CS_MAX];
static int g_csCount, g_csReplaced;
static HRESULT (WINAPI *o_CreatePixelShader)(IDirect3DDevice9 *, const DWORD *, IDirect3DPixelShader9 **);

static int cs_on(void) { return cfg.cs_custom || cfg.cs_dump; }

/* Length in tokens including the end token, at most max; 0 = not a shader of this kind. Data that could look like an end
   token (comments, the values of def) is stepped over. */
static int cs_tokens(const DWORD *fn, int pixel, int max) {
    if (!fn || max < 2 || (fn[0] & 0xffff0000u) != (pixel ? 0xffff0000u : 0xfffe0000u)) return 0;
    for (int i = 1; i < max; i++) {
        DWORD t = fn[i];
        if (t == 0x0000ffffu) return i + 1;
        if (t & 0x80000000u) continue;                                       /* parameter */
        if ((t & 0xffffu) == 0xfffeu) i += (int)((t >> 16) & 0x7fffu);       /* comment */
        else if ((t & 0xffffu) == 81) i += 5;                                /* def: register and 4 floats */
    }
    return 0;
}

static unsigned long long cs_hash(const DWORD *fn, int n) {
    unsigned long long h = 14695981039346656037ull;
    for (int i = 0; i < n; i++) {
        if (i && !(fn[i] & 0x80000000u) && (fn[i] & 0xffffu) == 0xfffeu) { i += (int)((fn[i] >> 16) & 0x7fffu); continue; }
        int def = i && !(fn[i] & 0x80000000u) && (fn[i] & 0xffffu) == 81;
        for (int last = def && i + 5 < n ? i + 5 : i; ; i++) {
            for (int b = 0; b < 32; b += 8) { h ^= (fn[i] >> b) & 255u; h *= 1099511628211ull; }
            if (i >= last) break;
        }
    }
    return h;
}

static void cs_name(unsigned long long h, int pixel, char out[32]) {
    wsprintfA(out, "%s_%08x%08x", pixel ? "ps" : "vs", (unsigned)(h >> 32), (unsigned)h);
}

static int cs_load_compiler(void) {
    if (g_csLoaded) return g_csLoaded > 0;
    char p[MAX_PATH];
    UINT n = GetSystemDirectoryA(p, MAX_PATH - 24);
    g_csLoaded = -1;
    if (!n || n >= MAX_PATH - 24) return 0;
    lstrcatA(p, "\\d3dcompiler_47.dll");
    HMODULE m = LoadLibraryA(p);
    if (!m) { slog("Shaders: %s not loaded (error %lu): only .cso files work, no dump", p, GetLastError()); return 0; }
    g_csCompile = (CsCompileFn)pe_export(m, "D3DCompile");
    g_csAssemble = (CsAssembleFn)pe_export(m, "D3DAssemble");
    g_csDisasm = (CsDisasmFn)pe_export(m, "D3DDisassemble");
    g_csLoaded = 1;
    return 1;
}

/* Direct3D 9 leaves the game's x87 unit at single precision; the compiler reads numbers with it. */
static WORD cs_fpu_full(void) {
    WORD old, full = 0x027f;
    __asm__ volatile("fnstcw %0" : "=m"(old));
    __asm__ volatile("fldcw %0" : : "m"(full));
    return old;
}
static void cs_fpu_restore(WORD cw) { __asm__ volatile("fnclex\n\tfldcw %0" : : "m"(cw)); }

static void cs_release(CsBlob *b) { if (b) b->vt->Release(b); }

/* Whole file, zero terminated; NULL = not there, empty or too big. */
static char *cs_read(const char *path, DWORD *size) {
    HANDLE f = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (f == INVALID_HANDLE_VALUE) return NULL;
    DWORD n = GetFileSize(f, NULL), got = 0;
    char *b = n && n <= CS_MAX_FILE ? malloc(n + 1) : NULL;
    if (b && (!ReadFile(f, b, n, &got, NULL) || got != n)) { free(b); b = NULL; }
    CloseHandle(f);
    if (!b) { slog("Shaders: %s is empty, over 1 MB or can't be read", path); return NULL; }
    b[n] = 0;
    *size = n;
    return b;
}

/* "// target: vs_2_a" within the first 4096 characters, else shader model 2. */
static void cs_target(const char *text, int pixel, char out[16]) {
    const char *t = strstr(text, "// target:");
    lstrcpyA(out, pixel ? "ps_2_0" : "vs_2_0");
    if (!t || t - text > 4096) return;
    t += 10;
    while (*t == ' ' || *t == '\t') t++;
    int n = 0;
    while (n < 15 && ((t[n] >= 'a' && t[n] <= 'z') || (t[n] >= '0' && t[n] <= '9') || t[n] == '_')) n++;
    if (n) { memcpy(out, t, (size_t)n); out[n] = 0; }
}

/* One candidate file: its bytecode (malloc), or NULL with *exists telling whether there was a file at all. */
static DWORD *cs_build(const char *path, const char *ext, int pixel, int *exists) {
    *exists = GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES;
    if (!*exists) return NULL;
    DWORD size = 0, *code = NULL;
    char *text = cs_read(path, &size);
    if (!text) return NULL;
    const void *bytes = text;
    SIZE_T n = size;
    CsBlob *blob = NULL, *err = NULL;
    HRESULT hr = S_OK;
    char target[16] = "";
    if (strcmp(ext, "cso")) {
        int hlsl = !strcmp(ext, "hlsl");
        hr = E_NOTIMPL;
        if (cs_load_compiler() && (hlsl ? (void *)g_csCompile : (void *)g_csAssemble)) {
            WORD cw = cs_fpu_full();
            if (hlsl) {
                cs_target(text, pixel, target);
                hr = g_csCompile(text, size, path, NULL, CS_STANDARD_INCLUDE, "main", target, CS_OPTIMIZE, 0, &blob, &err);
            } else hr = g_csAssemble(text, size, path, NULL, NULL, 0, &blob, &err);
            cs_fpu_restore(cw);
        }
        if (FAILED(hr) || !blob) {
            slog("Shaders: %s not usable (0x%lx)%s%s: %.1500s", path, hr, target[0] ? ", target " : "", target,
                 err ? (const char *)err->vt->GetBufferPointer(err) : "no message");
            goto done;
        }
        bytes = blob->vt->GetBufferPointer(blob); n = blob->vt->GetBufferSize(blob);
    }
    int tokens = n / 4 <= CS_MAX_TOKENS ? cs_tokens(bytes, pixel, (int)(n / 4)) : 0;
    if (!tokens) { slog("Shaders: %s isn't a Direct3D 9 %s shader", path, pixel ? "pixel" : "vertex"); goto done; }
    code = malloc((size_t)tokens * 4);
    if (code) memcpy(code, bytes, (size_t)tokens * 4);
done:
    cs_release(blob); cs_release(err);
    free(text);
    return code;
}

static void cs_write_dump(const DWORD *fn, int tokens, const char *name) {
    char dir[MAX_PATH + 32], path[MAX_PATH + 80];
    snprintf(dir, sizeof dir, "%s\\dump", cfg.cs_folder);
    snprintf(path, sizeof path, "%s\\%s.asm", dir, name);
    if (GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES) return;   /* same name = same shader */
    if (!cs_load_compiler() || !g_csDisasm) return;
    CsBlob *text = NULL;
    WORD cw = cs_fpu_full();
    HRESULT hr = g_csDisasm(fn, (SIZE_T)tokens * 4, 0, NULL, &text);
    cs_fpu_restore(cw);
    if (FAILED(hr) || !text) { slog("Shaders: %s not disassembled (0x%lx)", name, hr); return; }
    CreateDirectoryA(cfg.cs_folder, NULL);
    CreateDirectoryA(dir, NULL);
    FILE *f = fopen(path, "wb");
    if (f) {
        const char *s = text->vt->GetBufferPointer(text);
        SIZE_T n = text->vt->GetBufferSize(text);
        while (n && !s[n - 1]) n--;                                     /* its terminating zero */
        fwrite(s, 1, n, f);
        fclose(f);
    } else slog("Shaders: can't write %s", path);
    cs_release(text);
}

/* What to create for a shader the game asks for: the replacement's bytecode, or NULL for the game's own. Files are read
   once per shader and run of the game. */
static const DWORD *cs_lookup(const DWORD *fn, int pixel, CsEntry **entry) {
    *entry = NULL;
    int tokens = cs_tokens(fn, pixel, CS_MAX_TOKENS);
    if (!tokens) return NULL;
    unsigned long long h = cs_hash(fn, tokens);
    for (int i = 0; i < g_csCount; i++)
        if (g_cs[i].hash == h && g_cs[i].pixel == pixel) { *entry = &g_cs[i]; return g_cs[i].code; }
    if (g_csCount >= CS_MAX) return NULL;
    CsEntry *e = &g_cs[g_csCount++];
    e->hash = h; e->pixel = pixel; e->code = NULL;
    *entry = e;
    char name[32], path[MAX_PATH + 64];
    cs_name(h, pixel, name);
    if (cfg.cs_dump) cs_write_dump(fn, tokens, name);
    static const char *const ext[3] = { "hlsl", "asm", "cso" };
    for (int i = 0; cfg.cs_custom && i < 3 && !e->code; i++) {
        int exists;
        snprintf(path, sizeof path, "%s\\%s.%s", cfg.cs_folder, name, ext[i]);
        e->code = cs_build(path, ext[i], pixel, &exists);
        if (exists) break;                                              /* a broken file doesn't hide behind another one */
    }
    if (e->code) {
        g_csReplaced++;
        slog("Shaders: %s (%cs_%lu_%lu, %d tokens) replaced by %s (%cs_%lu_%lu)", name, pixel ? 'p' : 'v', (fn[0] >> 8) & 255,
             fn[0] & 255, tokens, path, pixel ? 'p' : 'v', (e->code[0] >> 8) & 255, e->code[0] & 255);
        if (((e->code[0] >> 8) & 255) >= 3)
            slog("Shaders: shader model 3 only works when the vertex and the pixel shader of a draw both use it");
    } else slog("Shaders: %s (%cs_%lu_%lu, %d tokens): the game's", name, pixel ? 'p' : 'v', (fn[0] >> 8) & 255, fn[0] & 255, tokens);
    return e->code;
}

static void cs_refused(CsEntry *e, HRESULT hr) {
    char name[32];
    cs_name(e->hash, e->pixel, name);
    slog("Shaders: the driver refused the replacement of %s (0x%lx), the game's is used", name, hr);
    free(e->code); e->code = NULL;
    g_csReplaced--;
}

/* particles.c's CreateVertexShader hook. *replaced tells whether *out is a file's shader. */
HRESULT shaders_create_vs(IDirect3DDevice9 *dev, const DWORD *fn, IDirect3DVertexShader9 **out, int *replaced) {
    *replaced = 0;
    if (cs_on() && dev == g_dev && !g_inRuntimePresent && out) {
        CsEntry *e;
        const DWORD *code = cs_lookup(fn, 0, &e);
        if (code) {
            HRESULT hr = particles_create_shader(dev, code, out);
            if (SUCCEEDED(hr)) { *replaced = 1; return hr; }
            cs_refused(e, hr);
        }
    }
    return particles_create_shader(dev, fn, out);
}

/* Past our own hook, for SH3Fix's shaders (post.c, softpart.c). */
HRESULT shaders_create_own_ps(IDirect3DDevice9 *dev, const DWORD *fn, IDirect3DPixelShader9 **out) {
    return o_CreatePixelShader ? o_CreatePixelShader(dev, fn, out) : IDirect3DDevice9_CreatePixelShader(dev, fn, out);
}

static HRESULT WINAPI h_CreatePixelShader(IDirect3DDevice9 *dev, const DWORD *fn, IDirect3DPixelShader9 **out) {
    if (dev == g_dev && !g_inRuntimePresent && out) {
        CsEntry *e;
        const DWORD *code = cs_lookup(fn, 1, &e);
        if (code) {
            HRESULT hr = o_CreatePixelShader(dev, code, out);
            if (SUCCEEDED(hr)) return hr;
            cs_refused(e, hr);
        }
    }
    return o_CreatePixelShader(dev, fn, out);
}

/* The sun for replacement pixel shaders: c20 = direction to it in the world, 1 (0 while none is known); c21 = its light.
   EnvSim.act has two directional lights that follow the sun: the sunlight itself, and its reflection off the water, which
   shines upwards and whose colour says how strongly the sea should glitter in this weather. Kernel gives Direct3D a
   light's direction as the active camera sees it, so the camera's axes turn it back. The game's shaders stop at c7. */
#define CS_SUN_REG 20
#define CS_CAM_ROT 0x6c       /* sCamera world transform: 3x3 rotation, the camera's axes in its columns */
#define CS_GLITTER_FULL 0.22f /* the reflection light against the sunlight in clear weather, at any height of the sun
                                 (OAE 0.23, GWX 0.26; OAE under cloud 0.10) */
static float g_csCamRot[9];
static int g_csCamKnown, g_csSunLogs;
static float g_csReflect = -1.0f, g_csSunLogged[6];          /* the reflection light's brightest channel, -1 = none yet */
static HRESULT (WINAPI *o_SetLight)(IDirect3DDevice9 *, DWORD, const D3DLIGHT9 *);

void shaders_camera(const void *cam) {
    if (!cam || !cfg.cs_custom) return;
    memcpy(g_csCamRot, (const BYTE *)cam + CS_CAM_ROT, sizeof g_csCamRot);
    g_csCamKnown = 1;
}

static float cs_max3(float a, float b, float c) { return a > b ? (a > c ? a : c) : (b > c ? b : c); }

/* 1 = the light is the sun, and sun[8] are the two registers. */
static int cs_sun(const D3DLIGHT9 *l, float sun[8]) {
    if (!g_csCamKnown || l->Type != D3DLIGHT_DIRECTIONAL) return 0;
    const float *d = &l->Direction.x, *m = g_csCamRot;
    float w[3], len = 0;
    for (int i = 0; i < 3; i++) { w[i] = -(m[i * 3] * d[0] + m[i * 3 + 1] * d[1] + m[i * 3 + 2] * d[2]); len += w[i] * w[i]; }
    if (!(len > 0.0001f)) return 0;
    len = 1.0f / sqrtf(len);
    float peak = cs_max3(l->Diffuse.r, l->Diffuse.g, l->Diffuse.b);
    if (w[1] * len < -0.5f) {                             /* the reflection: always from 55 degrees below */
        g_csReflect = peak;
        return 0;
    }
    float g = g_csReflect < 0 || peak < 0.001f ? 1.0f : g_csReflect / (peak * CS_GLITTER_FULL);
    g = g < 0.25f ? 0.25f : g > 1.0f ? 1.0f : g;
    for (int i = 0; i < 3; i++) sun[i] = w[i] * len;
    sun[3] = 1.0f;
    sun[4] = l->Diffuse.r * g; sun[5] = l->Diffuse.g * g; sun[6] = l->Diffuse.b * g;
    sun[7] = g;
    return 1;
}

static HRESULT WINAPI h_SetLight(IDirect3DDevice9 *dev, DWORD index, const D3DLIGHT9 *l) {
    float s[8];
    if (dev == g_dev && l && !g_inRuntimePresent && cs_sun(l, s)) {
        IDirect3DDevice9_SetPixelShaderConstantF(dev, CS_SUN_REG, s, 2);
        float moved = 0;
        for (int i = 0; i < 6; i++) { float now = s[i < 3 ? i : i + 1], e = now - g_csSunLogged[i]; moved = cs_max3(moved, e, -e); }
        if ((!g_csSunLogs || moved > 0.2f) && g_csSunLogs < 12) {
            g_csSunLogs++;
            for (int i = 0; i < 6; i++) g_csSunLogged[i] = s[i < 3 ? i : i + 1];
            slog("Shaders: sun for c20/c21: direction %.2f %.2f %.2f, light %.2f %.2f %.2f, glitter %.2f (light %lu)",
                 s[0], s[1], s[2], s[4], s[5], s[6], s[7], index);
        }
    }
    return o_SetLight(dev, index, l);
}

int shaders_on(void) { return cs_on(); }

/* device.c, with the other device hooks; the vertex shader hook is particles.c's. */
void shaders_hook_device(void **vt) {
    if (!cs_on()) return;
    MH_STATUS s = MH_CreateHook(vt[106], (void *)h_CreatePixelShader, (void **)&o_CreatePixelShader);
    slog("Shaders: custom=%d dump=%d folder %s%s, CreatePixelShader hook %s", cfg.cs_custom, cfg.cs_dump, cfg.cs_folder,
         GetFileAttributesA(cfg.cs_folder) == INVALID_FILE_ATTRIBUTES ? " (not there)" : "", MH_StatusToString(s));
    if (cfg.cs_custom)
        slog("Shaders: SetLight hook %s (the sun for replacement shaders)",
             MH_StatusToString(MH_CreateHook(vt[51], (void *)h_SetLight, (void **)&o_SetLight)));
}

void shaders_report(void) {
    if (cs_on()) slog("Shaders: %d of the game's shaders seen, %d replaced", g_csCount, g_csReplaced);
}
