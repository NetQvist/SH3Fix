// Kernel.dll imports Direct3DCreate9 from this d3d9.dll. Forward the game's call to the configured runtime
// and other calls to Windows' runtime. Load the runtime on demand, outside SH3Fix's DllMain.
// Find runtime exports through the PE table so OAE's Reflection Fix cannot redirect the lookup back to this proxy.
#include "sh3fix.h"

/* build.ps1 passes the profile name as a bare token. */
#ifndef SH3FIX_PROFILE_NAME
#define SH3FIX_PROFILE_NAME dev
#endif
#define SH3FIX_STR2(x) #x
#define SH3FIX_STR(x) SH3FIX_STR2(x)
#define SH3FIX_PROFILE SH3FIX_STR(SH3FIX_PROFILE_NAME)

/* Shown at the top of sh3fix.log. */
const char *proxy_build(void) { return "profile " SH3FIX_PROFILE ", " __DATE__ " " __TIME__; }

typedef IDirect3D9 *(WINAPI *Create9_t)(UINT);

/* Is v a return address right after a call instruction: E8 rel32, FF 15 [abs], FF /2 with a register or [reg+disp8]? */
static int after_call(UINT_PTR v) {
    if (!readable((void *)(v - 6), 6)) return 0;
    const BYTE *c = (const BYTE *)v;
    return c[-5] == 0xe8 || (c[-6] == 0xff && c[-5] == 0x15) || (c[-2] == 0xff && (c[-1] & 0xf8) == 0xd0) ||
           (c[-3] == 0xff && (c[-2] & 0x38) == 0x10 && (c[-2] & 0xc0) == 0x40);
}

/* Kernel.dll's Direct3DCreate9 call (the game's device): a return address into Kernel.dll, after a call, among the
   first n stack slots. Proxies and shims between Kernel and SH3Fix can add frames.
   1 when Kernel.dll isn't loaded (test programs). */
static int kernel_create9_call(void **stack, int n, UINT_PTR lo, UINT_PTR hi) {
    if (!lo) return 1;
    for (int i = 0; i < n; i++) {
        if (!readable(&stack[i], sizeof *stack)) break;
        UINT_PTR v = (UINT_PTR)stack[i];
        if (v >= lo + 6 && v < hi && after_call(v)) return 1;
    }
    return 0;
}

static HMODULE load_runtime(const char *path) {
    HMODULE runtime = GetModuleHandleA(path);
    return runtime ? runtime : LoadLibraryA(path);
}

static IDirect3D9 *create_from_runtime(HMODULE runtime, const char *path, UINT sdk) {
    Create9_t create = (Create9_t)pe_export(runtime, "Direct3DCreate9");
    if (create && create != Direct3DCreate9) return create(sdk);
    slog("proxy: %s has no usable Direct3DCreate9", path);
    return NULL;
}

static IDirect3D9 *create_through_reshade(const char *path, UINT sdk) {
    HMODULE reshade = load_runtime(path);
    if (!pe_export(reshade, "ReShadeVersion")) {
        slog("proxy: %s has no ReShadeVersion export; using Windows Direct3D", path);
        return NULL;
    }

    if (cfg.d3d9ex) {
        typedef HRESULT (WINAPI *Create9Ex_t)(UINT, IDirect3D9Ex **);
        Create9Ex_t create_ex = (Create9Ex_t)pe_export(reshade, "Direct3DCreate9Ex");
        IDirect3D9Ex *d3d = NULL;
        /* Use the runtime's current SDK version, even if Kernel calls Direct3DCreate9 with an older one. */
        HRESULT hr = create_ex ? create_ex(D3D_SDK_VERSION, &d3d) : E_NOINTERFACE;
        if (SUCCEEDED(hr) && d3d) {
            slog("proxy: ReShade Direct3DCreate9Ex succeeded");
            return (IDirect3D9 *)d3d;
        }
        slog("proxy: ReShade Direct3DCreate9Ex unavailable (0x%lx); trying ReShade Direct3DCreate9", hr);
    }

    IDirect3D9 *d3d = create_from_runtime(reshade, path, sdk);
    if (d3d) slog("proxy: ReShade Direct3DCreate9 succeeded");
    else slog("proxy: ReShade failed to create Direct3D; using Windows Direct3D");
    return d3d;
}

IDirect3D9 *WINAPI Direct3DCreate9(UINT sdk) {
    char a[MAX_PATH + 32], v[MAX_PATH + 32];
    void **stack = (void **)__builtin_frame_address(0) + 1;   /* our return address and up */
    mod_of((UINT_PTR)stack[0], a, sizeof a);
    int custom_runtime = g_altD3d9 || cfg.reshade_dll[0];
    int game_call = 0;
    if (cfg.enabled && custom_runtime) {
        UINT_PTR k = (UINT_PTR)GetModuleHandleA("Kernel.dll"), hi = 0;
        if (k) hi = k + ((IMAGE_NT_HEADERS *)(k + ((IMAGE_DOS_HEADER *)k)->e_lfanew))->OptionalHeader.SizeOfImage;
        game_call = kernel_create9_call(stack, 64, k, hi);
    }

    IDirect3D9 *r = NULL;
    const char *path = system_d3d9_path();
    const char *to = "System32";
    int through_reshade = 0;
    if (game_call && g_altD3d9) {
        r = create_from_runtime(load_runtime(real_d3d9_path()), real_d3d9_path(), sdk);
        if (r) { path = real_d3d9_path(); to = "D3D9Dll"; }
    } else if (game_call && cfg.reshade_dll[0]) {
        r = create_through_reshade(cfg.reshade_dll, sdk);
        if (r) { path = cfg.reshade_dll; to = "ReShade"; through_reshade = 1; }
    }
    if (!r) r = create_from_runtime(load_runtime(path), path, sdk);
    if (r && cfg.enabled && (!custom_runtime || game_call)) sh3fix_d3d9_ready(r, path, through_reshade);
    if (r) mod_of((UINT_PTR)*(void **)r, v, sizeof v); else strcpy(v, "-");
    slog("proxy: Direct3DCreate9(%u) from %s on thread %lu%s -> %s object %p (vtable in %s)", sdk, a,
         GetCurrentThreadId(), thread_tag(), to, (void *)r, v);
    return r;
}
