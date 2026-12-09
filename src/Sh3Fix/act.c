// act.c - the sh3fix.act entry: the plugin is loaded by sh3.exe's .act loader. SH3 Enhancer's d3d9.dll is removed from
// the game folder before SH3Fix is installed, so Kernel.dll's static d3d9.dll import is System32's (SysWOW64 for the
// 32-bit game), possibly through another mod's proxy above it (OAE's Reflection Fix winmm.dll rewrites Kernel's
// import slot) or a Windows compatibility shim (apphelp.dll).
// - DllMain (main.c install): MinHook the body of System32's Direct3DCreate9 export, the bottom of that chain. Its
//   first call hooks the runtime's CreateDevice (device.c).
// - [System] D3D9Dll (DXVK in a subfolder): the game's call (Kernel.dll's, found among the return addresses on the
//   stack) gets that runtime's Direct3D object instead of System32's; device.c hooks that runtime. Other callers (the
//   intro's video renderer) keep System32's. Without Kernel.dll in the process (the tests) every call is redirected.
// - [System] D3D9Ex: through device.c's CreateDevice fallback (ex_fallback_object). Nothing hands out an
//   IDirect3D9Ex at Direct3DCreate9. Switched off with D3D9Dll (main.c).
// Exports are found through the export table, not GetProcAddress: the Reflection Fix rewrites the .act's IAT entry.
#include "sh3fix.h"

/* build.ps1 -Profile: oae or gwx (which game the shipped sh3fix.ini is set up for), passed as a bare token. */
#ifndef SH3FIX_PROFILE_NAME
#define SH3FIX_PROFILE_NAME dev
#endif
#define SH3FIX_STR2(x) #x
#define SH3FIX_STR(x) SH3FIX_STR2(x)
#define SH3FIX_PROFILE SH3FIX_STR(SH3FIX_PROFILE_NAME)

/* Shown at the top of sh3fix.log. */
const char *act_build(void) { return "profile " SH3FIX_PROFILE ", " __DATE__ " " __TIME__; }

typedef IDirect3D9 *(WINAPI *Create9_t)(UINT);
static Create9_t o_sys;

/* Is v a return address right after a call instruction: E8 rel32, FF 15 [abs], FF /2 with a register or [reg+disp8]? */
static int act_after_call(UINT_PTR v) {
    if (!readable((void *)(v - 6), 6)) return 0;
    const BYTE *c = (const BYTE *)v;
    return c[-5] == 0xe8 || (c[-6] == 0xff && c[-5] == 0x15) || (c[-2] == 0xff && (c[-1] & 0xf8) == 0xd0) ||
           (c[-3] == 0xff && (c[-2] & 0x38) == 0x10 && (c[-2] & 0xc0) == 0x40);
}

/* Kernel.dll's Direct3DCreate9 call (the game's device): a return address into Kernel.dll, after a call, among the
   first n stack slots. Proxies and shims between Kernel and System32 add frames, so the immediate caller isn't enough.
   1 when Kernel.dll isn't loaded (test programs). */
int act_kernel_call(void **stack, int n, UINT_PTR lo, UINT_PTR hi) {
    if (!lo) return 1;
    for (int i = 0; i < n; i++) {
        if (!readable(&stack[i], sizeof *stack)) break;
        UINT_PTR v = (UINT_PTR)stack[i];
        if (v >= lo + 6 && v < hi && act_after_call(v)) return 1;
    }
    return 0;
}

/* [System] D3D9Dll's Direct3DCreate9 (loaded on the first call, not in DllMain). */
static Create9_t alt_create(void) {
    static Create9_t f;
    if (!f) {
        HMODULE m = GetModuleHandleA(real_d3d9_path());
        if (!m) m = LoadLibraryA(real_d3d9_path());
        f = m ? (Create9_t)pe_export((BYTE *)m, "Direct3DCreate9") : NULL;
        if (!f) slog("act: %s has no Direct3DCreate9: the game gets System32's runtime", real_d3d9_path());
    }
    return f;
}

static IDirect3D9 *WINAPI h_sys(UINT sdk) {
    char a[MAX_PATH + 32], v[MAX_PATH + 32];
    void **stack = (void **)__builtin_frame_address(0) + 1;   /* our return address and up */
    mod_of((UINT_PTR)stack[0], a, sizeof a);
    sh3fix_d3d9_ready();   /* hooks the runtime's CreateDevice once (its own Direct3DCreate9 call comes back here) */
    IDirect3D9 *r = NULL;
    const char *to = "System32";
    if (g_altD3d9) {
        UINT_PTR k = (UINT_PTR)GetModuleHandleA("Kernel.dll"), hi = 0;
        if (k) hi = k + ((IMAGE_NT_HEADERS *)(k + ((IMAGE_DOS_HEADER *)k)->e_lfanew))->OptionalHeader.SizeOfImage;
        /* 64 slots: the Reflection Fix's winmm.dll and Windows' apphelp shim sit between Kernel and System32 */
        Create9_t alt = act_kernel_call(stack, 64, k, hi) ? alt_create() : NULL;
        if (alt) { r = alt(sdk); to = "D3D9Dll"; }
    }
    if (!r) r = o_sys(sdk);
    if (r) mod_of((UINT_PTR)*(void **)r, v, sizeof v); else strcpy(v, "-");
    slog("act: System32 Direct3DCreate9(%u) from %s on thread %lu%s -> %s object %p (vtable in %s)", sdk, a,
         GetCurrentThreadId(), thread_tag(), to, (void *)r, v);
    return r;
}

/* main.c install(), in DllMain after MH_Initialize, before MH_EnableHook(MH_ALL_HOOKS). */
void act_attach(void) {
    HMODULE sys = GetModuleHandleA(system_d3d9_path());
    if (!sys) { slog("act: %s not loaded at DllMain: no d3d9 hooks", system_d3d9_path()); return; }
    Create9_t entry = (Create9_t)pe_export((BYTE *)sys, "Direct3DCreate9");
    MH_STATUS st = entry ? MH_CreateHook((void *)entry, (void *)h_sys, (void **)&o_sys) : MH_ERROR_FUNCTION_NOT_FOUND;
    slog("act: hook %s Direct3DCreate9 body: %s", system_d3d9_path(), MH_StatusToString(st));
}
