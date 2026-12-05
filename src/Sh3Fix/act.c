// act.c - the SH3Fix.act entry (build.ps1 -Act), in place of proxy.c: the same plugin loaded by sh3.exe's .act loader
// instead of as Kernel.dll's d3d9.dll import. Compiled only into the .act build (SH3FIX_ACT).
// - DllMain (main.c install): MinHook the body of System32's Direct3DCreate9 export, the bottom of the d3d9 chain
//   (Kernel -> Reflection Fix winmm.dll -> SH3 Enhancer d3d9.dll, if installed -> System32). Its first call hooks the
//   runtime's CreateDevice, as proxy.c's export does.
// - [System] D3D9Ex: only through device.c's CreateDevice fallback (ex_fallback_object). Nothing hands out an
//   IDirect3D9Ex at Direct3DCreate9; the Reflection Fix rewrites Kernel's import slot, so proxy.c's ex_wanted check
//   would refuse Kernel's call on OAE anyway.
// - SH3 Enhancer's d3d9.dll left installed (OAE's default) is neutralised: its Direct3DCreate9 export body returns the
//   System32 object unwrapped (no Enhancer wrapper, texture locks, clears or load-screen rewrite), and its global
//   WH_KEYBOARD hook is removed (9 May 2010 build, byte-checked). Only the ~0.3 s before the .act loads remains;
//   deleting d3d9.dll and d3d9.ini closes that too.
// - A SH3Fix d3d9.dll (proxy build) in the game folder: this .act stays passive (act_should_run).
// Exports are found through the export table, not GetProcAddress: the Reflection Fix rewrites the .act's IAT entry.
#include "sh3fix.h"

/* Shown at the top of sh3fix.log. */
const char *act_build(void) { return "oae-test3 tester (debug 4d844b2 + .act entry), " __DATE__; }

void sh3fix_proxy_ready(void);      /* device.c */
const char *real_d3d9_path(void);   /* main.c */

typedef IDirect3D9 *(WINAPI *Create9_t)(UINT);
static Create9_t o_sys, o_enh, sys_entry;

static void who(void *a, char *out, int n) {
    HMODULE m = NULL; char p[MAX_PATH], *s;
    if (!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)a, &m)) {
        snprintf(out, n, "%p", a); return;
    }
    GetModuleFileNameA(m, p, MAX_PATH);
    s = p + strlen(p); while (s > p && s[-1] != '\\') s--;
    snprintf(out, n, "%s+0x%lx", s, (unsigned long)((BYTE *)a - (BYTE *)m));
}

static void *export_of(BYTE *b, const char *name) {
    IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)(b + ((IMAGE_DOS_HEADER *)b)->e_lfanew);
    IMAGE_DATA_DIRECTORY *dd = &nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT];
    if (!dd->VirtualAddress) return NULL;
    IMAGE_EXPORT_DIRECTORY *ex = (IMAGE_EXPORT_DIRECTORY *)(b + dd->VirtualAddress);
    DWORD *names = (DWORD *)(b + ex->AddressOfNames), *funcs = (DWORD *)(b + ex->AddressOfFunctions);
    WORD *ords = (WORD *)(b + ex->AddressOfNameOrdinals);
    for (DWORD i = 0; i < ex->NumberOfNames; i++) if (!strcmp((char *)b + names[i], name)) return b + funcs[ords[i]];
    return NULL;
}

static int has_bytes(BYTE *b, DWORD n, const char *s) {
    DWORD l = (DWORD)strlen(s);
    for (DWORD i = 0; i + l <= n; i++) if (b[i] == (BYTE)s[0] && !memcmp(b + i, s, l)) return 1;
    return 0;
}

static IDirect3D9 *WINAPI h_sys(UINT sdk) {
    char a[MAX_PATH + 32], v[MAX_PATH + 32];
    who(__builtin_return_address(0), a, sizeof a);
    sh3fix_proxy_ready();   /* hooks the runtime's CreateDevice once (its own Direct3DCreate9 call comes back here) */
    IDirect3D9 *r = o_sys(sdk);
    if (r) who(*(void **)r, v, sizeof v); else strcpy(v, "-");
    slog("act: System32 Direct3DCreate9(%u) from %s -> %p (vtable in %s)", sdk, a, (void *)r, v);
    return r;
}

static IDirect3D9 *WINAPI h_enh(UINT sdk) {
    char a[MAX_PATH + 32];
    who(__builtin_return_address(0), a, sizeof a);
    slog("act: SH3 Enhancer's Direct3DCreate9(%u) from %s: bypassed, the System32 object is returned unwrapped", sdk, a);
    return sys_entry(sdk);   /* the hooked System32 export: h_sys */
}

/* 9 May 2010 build (ticket 13): timestamp/size, export prologue at RVA 0x11E0, keyboard-hook install at RVA 0x6EED
   storing the handle at RVA 0x28000. */
static int enh_exact(BYTE *b, IMAGE_NT_HEADERS *nt, void *exp) {
    UINT_PTR base = (UINT_PTR)b;
    static const BYTE pro[] = {0x53, 0x8b, 0x5c, 0x24, 0x08, 0x56, 0x53, 0xff, 0x15};
    int kb = b[0x6eed] == 0x6a && b[0x6eee] == 0x00 && b[0x6eef] == 0x56 && b[0x6ef0] == 0x68 &&
             *(UINT_PTR *)(b + 0x6ef1) == base + 0x6860 && b[0x6ef5] == 0x6a && b[0x6ef6] == 0x02 &&
             b[0x6ef7] == 0xff && b[0x6ef8] == 0x15 && b[0x6efd] == 0xa3 && *(UINT_PTR *)(b + 0x6efe) == base + 0x28000;
    int ep = !memcmp(b + 0x11e0, pro, sizeof pro);
    int ts = nt->FileHeader.TimeDateStamp == 0x4BE696B1 && nt->OptionalHeader.SizeOfImage == 0x36000;
    return kb && ep && ts && exp == (void *)(b + 0x11e0);
}

static void neutralise_enhancer(void) {
    char game[MAX_PATH], *s;
    GetModuleFileNameA(NULL, game, MAX_PATH);
    s = strrchr(game, '\\'); if (s) s[1] = 0;
    strcat(game, "d3d9.dll");
    BYTE *b = (BYTE *)GetModuleHandleA(game);
    if (!b) { slog("act: no game-folder d3d9.dll loaded"); return; }
    if (b == (BYTE *)GetModuleHandleA(real_d3d9_path())) return;
    IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)(b + ((IMAGE_DOS_HEADER *)b)->e_lfanew);
    if (export_of(b, "SH3FixBuild")) { slog("act: the game-folder d3d9.dll is a SH3Fix proxy build: left alone"); return; }
    if (!has_bytes(b, nt->OptionalHeader.SizeOfImage, "SH3 enhancer dll loaded")) {
        slog("act: game-folder d3d9.dll at %p is not SH3 Enhancer: left alone", (void *)b); return;
    }

    void *exp = export_of(b, "Direct3DCreate9");
    int exact = enh_exact(b, nt, exp);
    slog("act: SH3 Enhancer d3d9.dll at %p (%s build), Direct3DCreate9 export at +0x%lx", (void *)b,
         exact ? "9 May 2010" : "unknown", exp ? (unsigned long)((BYTE *)exp - b) : 0ul);
    if (exp && *(BYTE *)exp != 0xE9) {
        MH_STATUS st = MH_CreateHook(exp, (void *)h_enh, (void **)&o_enh);
        slog("act: bypass Enhancer's Direct3DCreate9: %s", MH_StatusToString(st));
    } else slog("act: Enhancer's Direct3DCreate9 export missing or already hooked: not bypassed");
    if (!exact) { slog("act: unknown Enhancer build: keyboard hook left alone (input-blocking fix not guaranteed)"); return; }
    HHOOK *slot = (HHOOK *)(b + 0x28000), h = *slot;
    if (!h) { slog("act: Enhancer keyboard hook: none installed"); return; }
    BOOL ok = UnhookWindowsHookEx(h);
    DWORD old;
    if (ok && VirtualProtect(slot, sizeof *slot, PAGE_READWRITE, &old)) { *slot = NULL; VirtualProtect(slot, sizeof *slot, old, &old); }
    slog("act: Enhancer keyboard hook %p: UnhookWindowsHookEx = %d%s", (void *)h, ok, ok ? ", slot zeroed" : "");
}

/* main.c install(), first thing: 0 when the game folder's d3d9.dll is a SH3Fix proxy build (it loaded first, does the
   job and writes sh3fix.log). */
int act_should_run(void) {
    char game[MAX_PATH], *s;
    GetModuleFileNameA(NULL, game, MAX_PATH);
    s = strrchr(game, '\\'); if (s) s[1] = 0;
    strcat(game, "d3d9.dll");
    BYTE *b = (BYTE *)GetModuleHandleA(game);
    return !(b && export_of(b, "SH3FixBuild"));   /* called before the log opens: nothing is logged */
}

/* main.c install(), in DllMain after MH_Initialize, before MH_EnableHook(MH_ALL_HOOKS). */
void act_attach(void) {
    HMODULE sys = GetModuleHandleA(real_d3d9_path());
    if (!sys) { slog("act: %s not loaded at DllMain: no d3d9 hooks", real_d3d9_path()); return; }
    sys_entry = (Create9_t)export_of((BYTE *)sys, "Direct3DCreate9");
    MH_STATUS st = sys_entry ? MH_CreateHook((void *)sys_entry, (void *)h_sys, (void **)&o_sys) : MH_ERROR_FUNCTION_NOT_FOUND;
    slog("act: hook %s Direct3DCreate9 body: %s", real_d3d9_path(), MH_StatusToString(st));
    neutralise_enhancer();
}
