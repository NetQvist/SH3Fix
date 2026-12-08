// act.c - the SH3Fix.act entry: the plugin is loaded by sh3.exe's .act loader. SH3 Enhancer's d3d9.dll is removed from
// the game folder before SH3Fix is installed, so Kernel.dll's static d3d9.dll import is System32's (SysWOW64 for the
// 32-bit game), possibly through another mod's proxy above it (OAE's Reflection Fix winmm.dll rewrites Kernel's
// import slot).
// - DllMain (main.c install): MinHook the body of System32's Direct3DCreate9 export, the bottom of that chain. Its
//   first call hooks the runtime's CreateDevice (device.c).
// - [System] D3D9Ex: through device.c's CreateDevice fallback (ex_fallback_object). Nothing hands out an
//   IDirect3D9Ex at Direct3DCreate9.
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

static IDirect3D9 *WINAPI h_sys(UINT sdk) {
    char a[MAX_PATH + 32], v[MAX_PATH + 32];
    mod_of((UINT_PTR)__builtin_return_address(0), a, sizeof a);
    sh3fix_d3d9_ready();   /* hooks the runtime's CreateDevice once (its own Direct3DCreate9 call comes back here) */
    IDirect3D9 *r = o_sys(sdk);
    if (r) mod_of((UINT_PTR)*(void **)r, v, sizeof v); else strcpy(v, "-");
    slog("act: System32 Direct3DCreate9(%u) from %s on thread %lu%s -> %p (vtable in %s)", sdk, a, GetCurrentThreadId(),
         thread_tag(), (void *)r, v);
    return r;
}

/* main.c install(), in DllMain after MH_Initialize, before MH_EnableHook(MH_ALL_HOOKS). */
void act_attach(void) {
    HMODULE sys = GetModuleHandleA(real_d3d9_path());
    if (!sys) { slog("act: %s not loaded at DllMain: no d3d9 hooks", real_d3d9_path()); return; }
    Create9_t entry = (Create9_t)pe_export((BYTE *)sys, "Direct3DCreate9");
    MH_STATUS st = entry ? MH_CreateHook((void *)entry, (void *)h_sys, (void **)&o_sys) : MH_ERROR_FUNCTION_NOT_FOUND;
    slog("act: hook %s Direct3DCreate9 body: %s", real_d3d9_path(), MH_StatusToString(st));
}
